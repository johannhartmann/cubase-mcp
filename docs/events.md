# Events: what happened in Cubase between two calls

Status: steps 1-4 of the proposal below are implemented, with mixer and transport events (2026-12-15, verified
live in Cubase Pro 16.0.5.174). Step 5 is optional and open.

## What a client gets

**Event types** (`events/list` has their schemas):

| Type | When | Data |
|---|---|---|
| `project.edited` | an undoable edit of the project. `by: "user"` for an edit in Cubase's window (detected from Cubase's change notification, then compared with the last known state of tracks, notes, markers and tempo), otherwise the client label of the MCP client that made it | `tracks` changed / added / removed / renamed, `markers_changed`, `tempo_changed`, `may_conflict_with` (change sets whose tracks the user touched), or `tool`, `change_set` for a client's edit; always `summary` |
| `project.opened`, `project.closed` | the active project changed (checked once a second) | `project {id, name, tracks}` |
| `selection.changed` | the user selected other parts or notes; only while some client listens (a call to `wait_for_event`, `get_events`, `events/poll` or an open `events/stream` in the last 60 s), stable for one second | `empty`, `parts` (at most 20, with ids), `note_count` |
| `mixer.changed` | the user moved a fader or pan, switched mute or solo, loaded, removed, replaced or bypassed an insert, added, removed, rerouted or changed a send (level, on, pre/post), changed the channel EQ (band on, type, frequency, gain, Q, inversion, bypass), or loaded, removed, replaced or bypassed a channel strip module (gate, compressor, tools, saturation, limiter) or changed one of its parameters (not in Cubase's undo history, so Cubase sends no notification: the mixer is read every second while some client listens, every five seconds otherwise, and before a tool changes the project); reported once the value stopped moving | `channels` with `changes`: `volume_db`, `pan`, `mute`, `solo` as `{from, to}`; `inserts`, `sends` as `[{slot, what, from, to}]` (`what`: `added`, `removed` or the field); `eq` as `[{band, what, from, to}]`; `strip` as `[{slot, module, what, name, from, to}]` (`what`: `added`, `removed`, `module`, `bypass` or `param`; meters are left out); `may_conflict_with` |
| `transport.started`, `transport.stopped` | playback or recording started or stopped (read four times a second through `ITransportDevice3::isRunning`, [internals.md](internals.md#6b-change-notifications--verified)); `by` the user, or the client whose `transport` call did it | `summary` |
| `render.finished` | `export_mix`, `analyze_audio`, `compare_tracks` or `compare_reference` rendered a file | `file`, `tool` |

Not reported: parameters inside an insert effect's or instrument's own window, and automation changed by hand
(not compared), the cursor
position and locating (reading the cursor needs the locator trick, which is not done in a poll). While a render
runs, the mixer and the transport are not checked: renders switch solo buttons for stems and run the engine.
`diagnostics` lists the feature `events` with the internals it needs.

A client is never told about its own edits (it already has the result). Payloads are data: ids, names, ranges and a
plain summary.

**Three ways to receive them:**

1. **Every client, nothing to set up**: every tool result carries `since_your_last_call` (`events`, a one-line
   `note`; in an error result only the note, after the error text) when something happened since this client's
   previous call: at most 12 events, only the latest selection, with `more` when there were more. `get_events` and
   `wait_for_event` do not carry it; they mark everything up to now as seen.
2. **Tools**: `get_events {cursor, types, limit}` reads the journal; `wait_for_event {types, cursor, timeout_s}`
   returns on the first matching event (at most 600 s, default 120; progress every 10 s, cancellable), e.g. "wait
   until I've played something in, then quantize it".
3. **Events extension** (`io.modelcontextprotocol/events`, SEP-3415) on the 2026-07-28 endpoint, also through
   `cubase-mcp-stdio`: `events/list`, `events/poll` (`nextPollMs` 2000) and `events/stream` (SSE: `active`, then
   `event` with a cursor, `heartbeat`; `terminated` when access is paused). Parameters: `include_own`, and `by`
   (`user`, `client`, `any`) for `project.edited`. In Claude Code (beta) set
   `CLAUDE_CODE_EXPERIMENTAL_MCP_EVENTS=1` and ask Claude to subscribe, e.g. to `project.edited` with `by: "user"`.

The journal keeps the last 2000 events in memory. A cursor is `<epoch>-<seq>`; a cursor from before a restart of
Cubase or older than the journal reads from the oldest event kept and says `truncated`. In the `paused` access mode
nothing is delivered.

**Implementation**: `source/events.cpp` (journal, cursors, filters, waiting; also in the test host) and
`source/watch.cpp` (the dependency on the project root and the watcher thread, plug-in only). The watcher never
blocks Cubase's main thread to deliver an event: the notification only marks the project dirty; a thread reads the
project (through the main thread, like a tool) once it has been quiet for 400 ms. Before a tool changes the project
a pending user edit is recorded, and after it the tool's result becomes the new comparison state, so a tool's edits
are never taken for the user's. Tests: `tests/events_test.py` (test host) and the `events` step of
`tests/live_test.py` (in Cubase: another client's edits, no edit taken for the user's across the whole suite,
renders, timeouts).

## Reviewing a recording or an edit (issue #63)

`review_passage` builds on these events for one opt-in passage per client: `arm` (track, range, analyses) captures
the parts there by id and content, `check` (with `wait_s`) reads the journal from that point. A stop by the user
without an edit of the track is ordinary playback; a client's transport, renders, other tracks and the assistant's own
edits are ignored (its edits become the new starting state); an event seen twice (a replay after a reconnection) counts
once. After the user's stop or edit the review waits until the track has been quiet for `settle_s`, then compares the
content: fresh, changed and removed parts. The origin is "recording" only for new parts that came while the transport
ran or as it stopped, "edit" for changes while it was stopped, and "uncertain" otherwise (an edit right after a stop,
recording and edit mixed, missed events). Only that passage is analyzed; nothing is changed.

## Research (2026-12-15)

## Why

Today an assistant only learns what happened in Cubase when it calls a tool. It cannot know that the user edited
the chorus by hand after its change, opened another project, or selected a part to talk about. Change sets
(`list_changes`, `revert_changes`) already detect conflicts, but only when asked.

## What Cubase offers (verified live, Cubase Pro 16.0.5.174)

| Source | How | Result |
|---|---|---|
| Change notifications | `IHostClasses::createInstance(IUpdateHandler)` returns Cubase's own `Steinberg::UpdateHandler` (also `IUpdateManager`) - the documented VST3 Base mechanism (`pluginterfaces/base/iupdatehandler.h`). `addDependent(object, IDependent*)` on host objects. | Works. |
| Active project root (`MRoot`, from `IProjectInformation` slot 5) | dependent on it | `kChanged` (2x) on the main thread for **every undoable edit**: by MCP (add/rename/delete track, notes, tempo, markers, undo) **and by the user** (Edit > Delete in the window, then undo). Nothing while idle. |
| Same | non-undoable changes: mute button, selection, transport | no notification |
| Project closed | dependent on the closed project's root | no `kWillDestroy`/`kDestroyed` arrives; Cubase stays stable |
| Track objects, folder track | dependent on them | no notification for rename or notes (the root reports them) |
| `Transport::TransportDevice` (singleton via host classes), `SelectionProvider` | dependent on them | no notification for play/stop/cycle/locate or selection. `IController::lookup` on the transport device found none of 239 candidate value names |
| `IProjectNotification`, `IProjectStorageNotification`, `IApplicationEventHook`/`IEventHookRegistry` (`PlugEventHandler`) | implemented by many Cubase components | not explored: probably how Cubase itself announces project open/close/save and app events; the registry needs decompiling before any call |

Consequences:

- **"The project changed"** is a real push signal: coalesce the root's `kChanged` (about 300 ms), then work out
  what changed with the existing fingerprint and undo history. A change while no MCP call is running is the
  user's: "edited by the user since the assistant's last change", per change set.
- **Project opened / closed / switched**: compare the active project's id on a cheap main-thread timer (1 Hz), move
  the dependency to the new root. Before relying on `removeDependent` for a project that is already closed,
  decompile `UpdateHandler::removeDependent` (it must not touch the dead object).
- **Selection**: poll `getSelection` (ids only) while a client listens, every 250-500 ms, report changes debounced.
- **Transport state**: `ITransportRegistry` (two slots) holds a single pointer, not a list of listeners: registering
  there would push out Cubase's own. Comparing the `TransportDevice` memory stopped and playing showed one byte
  that `ITransportDevice3` slot 5 returns (`isRunning`, a plain field read, fingerprinted like the other internals).
  It is polled; the cursor position is not (only through the locator trick).
- **Render finished**: already delivered as progress and the result; with the Tasks extension a client can let it
  run in the background.

## What MCP clients do with server events (researched 2026-12-15)

Spec 2026-07-28 (current) is stateless: the GET stream, `resources/subscribe` and resumability are gone;
`subscriptions/listen` carries only `list_changed` and `resources/updated`, which no major client turns into model
awareness (Claude Code drops `resources/updated`; Cursor's `list_changed` is unreliable).

Only two mechanisms make the model act on an event:

1. **Events extension (SEP-3415, final, `io.modelcontextprotocol/events`)** for 2026-07-28 servers: `events/list`
   (types with `inputSchema`, `payloadSchema`, `delivery`: poll / push / webhook), `events/poll`
   (`cursor`, `maxEvents`, returns `events`, `nextPollMs`), `events/stream` (push:
   `notifications/events/event {eventId, name, timestamp, data, cursor}`, heartbeat, active, terminated).
   Claude Code supports it as a public beta (`CLAUDE_CODE_EXPERIMENTAL_MCP_EVENTS=1`, v2.1.345+, interactive): the
   user asks Claude to subscribe, approves, and Claude starts working when an event arrives. Also OpenCode, Docker
   Agent, fast-agent; ChatGPT only by webhook (useless for a local server); not Claude Desktop, Cursor, VS Code, Codex.
2. **Claude Code channels** (research preview): `experimental["claude/channel"]`, notification
   `notifications/claude/channel {content, meta}`, stdio only, only on the legacy handshake (not 2026-07-28), and a
   custom server needs `--dangerously-load-development-channels`.

No other DAW MCP server (Ableton, Reaper, Bitwig, FL, Blender) pushes events.

## Proposal

In this order; each step works on its own. Steps 1-3 are implemented as described above.

1. **Event journal** in the extension: a ring buffer with a sequence number, fed by the root dependency, the
   project-id timer and (while someone listens) the selection poll. Types: `project.edited` (by `user` or by a
   client, with tracks/ranges touched and the change set affected), `project.opened`, `project.closed`,
   `selection.changed`, `render.finished`, later `transport.started`/`stopped`.
2. **For every client today**: every tool result gets a short `since_your_last_call` note when the user edited,
   switched projects or changed the selection in between ("the user changed the Keys track by hand; your change set
   cs_3 now conflicts there"), plus a tool `get_events {cursor}` and `wait_for_event {types, timeout_s}` (a long
   call that returns on the first matching event; with progress as heartbeat, cancellable). No client support
   needed, and the assistant decides when to listen.
3. **Events extension** on the 2026-07-28 endpoint (`events/list`, `events/poll`, `events/stream`; cursor = journal
   sequence; no webhooks). The bridge passes it through for stdio clients. Payloads are data only (ids, names,
   ranges), never text that reads like an instruction, since the client treats them as untrusted input anyway.
4. **Companion** (done): it subscribes to `project.edited` and `mixer.changed` through `events/stream`, refreshes
   Activity and Listen at once, lists your recent edits in Cubase and marks change sets you changed by hand since
   ("a revert keeps your edits"). It still reads the connection state every 3 seconds.
5. Optional: a channel mode in `cubase-mcp-stdio` (legacy handshake only) for Claude Code users who opt into
   channels; skip unless asked for, while it needs a development flag.

Rules: no event is sent for the assistant's own calls (it already has the result); bursts are coalesced; the
extension never blocks Cubase's main thread to deliver an event (the dependency only records and wakes a server
thread); `paused` access mode stops all event delivery.
