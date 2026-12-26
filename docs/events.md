# Events: what happened in Cubase between two calls

Implemented and verified live in Cubase Pro 16.0.5.174: the event journal, `since_your_last_call` in every tool
result, `get_events` / `wait_for_event`, the Events extension, and the companion's subscription. The background
research is at the end. The Windows follow-up, including live attribution and actual UI edits, is recorded in
[windows-pull-fixes.md](testing/windows-pull-fixes.md).

## What a client gets

**Event types** (`events/list` has their schemas):

| Type | When | Data |
|---|---|---|
| `project.edited` | an undoable edit of the project. `by: "user"` for an edit in Cubase's window (detected from Cubase's change notification, then compared with the last known state of tracks, notes, markers and tempo), the client label for an MCP edit, or `by: "unknown"` when a root notification cannot be attributed while the baseline is incomplete | `tracks` changed / added / removed / renamed, `markers_changed`, `tempo_changed`, `may_conflict_with` (change sets whose tracks the user touched), or `tool`, `change_set` for a client's edit; always `summary` |
| `project.opened`, `project.closed` | the active project changed (checked once a second) | `project {id, name, tracks?}` (count only after a complete scan) |
| `selection.changed` | the user selected other parts or notes; only while some client listens (a call to `wait_for_event`, `get_events`, `events/poll` or an open `events/stream` in the last 60 s), confirmed by two complete snapshots | `empty`, `parts` (at most 20, with ids), `note_count` |
| `mixer.changed` | the user moved a fader or pan, switched mute or solo, loaded, removed, replaced or bypassed an insert, added, removed, rerouted or changed a send (level, on, pre/post), changed the channel EQ (band on, type, frequency, gain, Q, inversion, bypass), or loaded, removed, replaced or bypassed a channel strip module (gate, compressor, tools, saturation, limiter) or changed one of its parameters (not in Cubase's undo history, so Cubase sends no notification: the mixer is scanned incrementally while some client listens; a tool edit invalidates the baseline); reported once the value stopped moving | `channels` with `changes`: `volume_db`, `pan`, `mute`, `solo` as `{from, to}`; `inserts`, `sends` as `[{slot, what, from, to}]` (`what`: `added`, `removed` or the field); `eq` as `[{band, what, from, to}]`; `strip` as `[{slot, module, what, name, from, to}]` (`what`: `added`, `removed`, `module`, `bypass` or `param`; meters are left out); `may_conflict_with` |
| `transport.started`, `transport.stopped` | playback or recording started or stopped (read four times a second through `ITransportDevice3::isRunning`, [internals.md](internals.md#6b-change-notifications--verified)); `by` the user, or the client whose `transport` call did it | `summary` |
| `render.finished` | a client's tool call rendered a file (`export_mix` and every tool that renders; not a tool that only reads existing files) | `file` (`files` when there are several), `tool`, `from`/`to` when known, `summary` |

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
   (`user`, `client`, `unknown`, `any`) for `project.edited`. A client that supports the extension subscribes, e.g. to
   `project.edited` with `by: "user"`; which clients did in 2026-12 is listed below.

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
renders, timeouts). The companion ([companion.md](companion.md)) subscribes to `project.edited` and `mixer.changed` through
`events/stream` and refreshes the menu bar app at once.

## Background reads, pause and deactivation

Windows and macOS use the same incremental watcher. Without an event listener or a poll in the last 60 seconds,
automatic project, selection, mixer and transport reads stop. Ordinary tool calls and diagnostics do not renew
this event-listener lease. Explicit tool requests still read the state they need.

Each background pass has a cooperative 16 ms UI execution budget. Queue waiting does not consume that budget.
An unfinished content scan resumes after a 12 ms polling delay. Idle passes use 50 ms.
The watcher checks the time budget between records, including inside large MIDI parts.
Only the current UI job can reuse the part's edit context. A partial scan alone does not count
as a hand edit. Host processing can cycle during a render while the project root still observes edits.
Track metadata is indexed once per observed revision and reused by content, selection and mixer readers.
A native collection iterator is consumed and released within one UI job; only retained COM references survive
between jobs, and a revision/project change invalidates them. Detailed content and selection reads resume
inside a track (parts and notes), so a dense single track can complete across many passes. Mixer channels are
read in phases. Only complete snapshots are compared. Large projects therefore take longer to report changes;
a mixer change needs two complete sweeps. Cold native dependency discovery runs on a request/background worker;
a shared worker-side reservation serializes metadata preparation with synchronous UI dispatch before a host
job is enqueued. Foreground and background UI calls never wait for the resolver lock. Background dispatch
yields when the reservation is busy; dialog-response jobs use a separate lane. A native call or a collection-reference
capture cannot be preempted, so 16 ms is a cooperative budget, not a hard latency guarantee.

Tool mutation hooks invalidate and coalesce background snapshots instead of synchronously scanning the whole
project and mixer before and after each edit. Notifications still count immediately for undo protection.
During an incomplete post-edit baseline, an otherwise unattributed notification produces
`project.edited` with `by: "unknown"`, `attribution: "unknown"`, `observation_gap: true`
and conservative change-set conflicts. A root notification has no author; for example, automation recording
can continue after its initiating tool has returned. Unknown-origin events match the `unknown` and `any`
filters, not `user` or `client`. Passage review checks their content and reports uncertain provenance; the
undo conflict counter remains conservative. Active client operations are classified for their full duration,
with the existing one-second late-notification window after completion. Mixer changes made before
its new baseline is complete cannot be attributed precisely. Explicit recovery fingerprints remain full reads;
this optimization does not replace undo safety with an incomplete background snapshot.

`cubase_status` reads basic project metadata and cached feature results. It neither enumerates all tracks nor
runs active feature probes. Use `diagnostics` when those checks are needed. Track/note counts from the last
complete content scan appear as `watcher.snapshot_tracks` and `watcher.snapshot_notes`; use
`content_snapshot_complete` to determine whether that scan is current.

Both the global `paused` flag and `default: "paused"` suspend automatic reads. Queued work checks the current
policy again before touching Cubase. VST `setActive(false)`, `setProcessing(false)` and standard bypass also
cancel background reads; removing the last extension stops its watcher. Resuming establishes fresh baselines
instead of reporting changes from an unobserved interval as a precise user edit.

**The toggle beside the extension name in Cubase's right zone is not a power switch.** In the installed Cubase
16.0.10.208 UI resource, `FlowRackSlot` binds it to `ShowEditor`; it shows/hides the editor. It does not call VST
deactivation or bypass. Use the companion's Pause control to suspend MCP access, or remove the extension.

`cubase_status` and `diagnostics` expose `watcher` counters, including completed mixer sweeps, content-snapshot
completion, background UI jobs, deferred passes and the maximum observed UI-job duration. Reading these
counters does not itself start the watcher. Windows latency sampling is available in
[`tests/windows_ui_latency.py`](../tests/windows_ui_latency.py); it measures main-window message dispatch,
not rendered frames or audio latency. See [the Windows polling validation](testing/windows-polling.md) and
[large-project and dense-track validation](testing/design-performance.md).

## Reviewing a recording or an edit (issue #63)

`review_passage` builds on these events for one opt-in passage per client: `arm` (track, range, analyses) captures
the parts there by id and content, `check` (with `wait_s`) reads the journal from that point. A stop by the user
without an edit of the track is ordinary playback; a client's transport, renders, other tracks and the assistant's own
edits are ignored (its edits become the new starting state); an event seen twice (a replay after a reconnection) counts
once. After the user's stop or edit the review waits until the track has been quiet for `settle_s`, then compares the
content: fresh, changed and removed parts. The origin is "recording" only for new parts that came while the transport
ran or as it stopped, "edit" for changes while it was stopped, and "uncertain" otherwise (an edit right after a stop,
recording and edit mixed, missed events). Only that passage is analyzed; nothing is changed.

## Background (researched 2026-12-15)

Before events, an assistant only learned what happened in Cubase when it called a tool. The design below came from
what Cubase offers and what MCP clients do with server events.

### What Cubase offers (verified live, Cubase Pro 16.0.5.174)

| Source | How | Result |
|---|---|---|
| Change notifications | `IHostClasses::createInstance(IUpdateHandler)` returns Cubase's own `Steinberg::UpdateHandler` (also `IUpdateManager`) - the documented VST3 Base mechanism (`pluginterfaces/base/iupdatehandler.h`). `addDependent(object, IDependent*)` on host objects. | Works. |
| Active project root (`MRoot`, from `IProjectInformation` slot 5) | dependent on it | `kChanged` (2x) on the main thread for **every undoable edit**: by MCP (add/rename/delete track, notes, tempo, markers, undo) **and by the user** (Edit > Delete in the window, then undo). Nothing while idle. |
| Same | non-undoable changes: mute button, selection, transport | no notification |
| Project closed | dependent on the closed project's root | no `kWillDestroy`/`kDestroyed` arrives; Cubase stays stable |
| Track objects, folder track | dependent on them | no notification for rename or notes (the root reports them) |
| `Transport::TransportDevice` (singleton via host classes), `SelectionProvider` | dependent on them | no notification for play/stop/cycle/locate or selection. `IController::lookup` on the transport device found none of 239 candidate value names |
| `IProjectNotification`, `IProjectStorageNotification`, `IApplicationEventHook`/`IEventHookRegistry` (`PlugEventHandler`) | implemented by many Cubase components | not explored: probably how Cubase itself announces project open/close/save and app events; the registry needs decompiling before any call |

How it is used: the root's `kChanged` is coalesced (the watcher waits until the project has been quiet for 400 ms)
and compared with the state after the last tool call; the active project's id is checked once a second; the
selection is read while a client listens; the transport state is the byte `ITransportDevice3` slot 5 returns
(`isRunning`), polled, since `ITransportRegistry` holds a single pointer, not a list of listeners. The cursor
position is not polled (only the locator trick reads it). Details: [internals.md](internals.md#6b-change-notifications--verified).

### What MCP clients did with server events (2026-12-15)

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

Not done: a channel mode in `cubase-mcp-stdio` for the second mechanism (legacy handshake only, behind a
development flag); skipped unless asked for.

Rules that hold: no event is sent for a client's own calls (it already has the result); bursts are coalesced; the
extension never blocks Cubase's main thread to deliver an event; `paused` access mode stops all event delivery;
payloads are data only (ids, names, ranges), never text that reads like an instruction.
