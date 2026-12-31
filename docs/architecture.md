# Architecture

MCP for Cubase is a VST3 plug-in that Cubase loads as an **extension** (a "project plug-in"). It runs an MCP server
inside the Cubase process and edits the open project through Cubase's own internal interfaces. The edits are
the same ones Cubase's editors make and show up in the UI at once; each result says how to take the change back.

```
  MCP client (any)                                       Cubase process
 ───────────────────────          ┌──────────────────────────────────────────────────────────┐
  POST /mcp  (JSON-RPC)  ───────► │ mcp_server.cpp   HTTP + JSON-RPC (server thread)         │
                                  │      │                                                   │
                                  │ tool_catalog.cpp tool definitions and schemas            │
                                  │      │                                                   │
                                  │      ├─► project_api.cpp ──► internal project model      │
                                  │      │     (tracks, parts, notes, edit transactions)     │
                                  │      ├─► host_bridge.cpp ──► projectplugin.bundle        │
                                  │      │     (export mix, locators, transport, tempo map)  │
                                  │      ├─► introspect.cpp  ──► command manager, debugging  │
                                  │      └─► audio_analysis / music_analysis (no Cubase)     │
                                  │                                                          │
                                  │ events.cpp       event journal ◄── watch.cpp (watcher    │
                                  │                  thread, Cubase's change notifications)  │
                                  │ abi_resolver.cpp finds Cubase internals by their code    │
                                  │ plugin.cpp       VST3 entry; gets the host context       │
                                  └──────────────────────────────────────────────────────────┘
```

## Components

| File | Role |
|---|---|
| `source/plugin.cpp` | VST3 factory and plug-in class (category `"Project Plugin Audio Class"`). In `initialize` it receives the host context, registers it, takes `IProjectPluginHost` from it and starts the MCP server. It is an audio effect with stereo pass-through, which is how Cubase hosts project plug-ins. |
| `source/mcp_server.cpp` | MCP Streamable HTTP transport on `127.0.0.1:7720/mcp`: one POST carries one JSON-RPC message (or, before 2025-06-18, a batch) and gets a JSON response; a `tools/call` with a progress token switches to an SSE response on its first progress report (`notifications/progress`, then the result). Cancellation: a closed response stream (2026-07-28) or `notifications/cancelled` (earlier revisions) sets the call's cancel flag (`Tools::CallContext`). No GET stream, no sessions. Serves both protocol eras on one endpoint: 2026-07-28 requests (version in `_meta`, `MCP-Protocol-Version`/`Mcp-Method`/`Mcp-Name` checked against the body, `server/discover`, `resultType` and cache hints, -32020/-32022 errors) and the `initialize` handshake of 2024-11-05 to 2025-11-25. On 2026-07-28 it also serves the Events extension (`events/list`, `events/poll`, `events/stream` as an SSE stream, see [events.md](events.md)). Validates `Host` and `Origin`, handles chunked bodies. |
| `source/tool_catalog.cpp` | Tool names, descriptions, JSON schemas, annotations, handlers and contracts. |
| `source/tools.cpp` | Dispatch, history and recovery. Converts between musical positions and seconds and turns handler exceptions into `isError` results. |
| `source/project_api.cpp` | Musical API on Cubase's internal project model: reads the track/part/note tree and writes through edit transactions. Holds the tempo/time-signature map (`TimeMap`) and pitch names. |
| `source/host_bridge.cpp` | Requests to Cubase's `projectplugin.bundle` service (`IProjectPluginHost::request`, JSON in and out). Used for `ExportMix`, `Locators`, `Transport`, `CreateTracks` (audio import) and `GetMusicalTrack` (tempo, signatures, chords, keys). |
| `source/introspect.cpp` | Calls into Cubase objects with a crash guard (`runGuarded`), the Cubase command manager (`run_command`) and the debug tool `debug_inspect`. |
| `source/events.cpp` | The event journal ([events.md](events.md)): the last 2000 events with cursors, filters per type and client, waiting for the next event, what each client has not seen yet (`since_your_last_call`), and the event types with their schemas for `events/list`. |
| `source/watch.cpp` | Plug-in only: registers as a dependent of the active project's root through Cubase's `UpdateHandler` (`IHostClasses`), and a watcher thread that compares changes against the last complete state and emits `project.edited`; unassignable root notifications during an incomplete baseline use `by: unknown` while preserving undo conflict protection, notices another project, and reads the selection while a client listens. |
| `source/skills.cpp`, `cmake/skills.cmake` | The Agent Skills over MCP (Skills extension, SEP-2640): the files of `.agents/skills` are compiled in with their SHA-256 and answered as `skills/list`, `skills/get` and resources `skill://…`. Extension and bridge share it, so a client started before Cubase has the skills too |
| `source/stdio_bridge.cpp` | `cubase-mcp-stdio`, a separate program for clients that only start local servers as processes (Claude Desktop, `.mcpb`). It reads JSON-RPC lines from stdin, POSTs each on its own thread (with the 2026-07-28 headers or the negotiated version) and writes the JSON answer or the SSE events to stdout. `notifications/cancelled` for a 2026-07-28 request closes its HTTP stream; for the handshake era it is forwarded. While nothing listens on the port it answers `initialize` itself with an empty tool list and sends `notifications/tools/list_changed` once the extension is reachable. |
| `source/audio_analysis.cpp` | Analysis of rendered files without Cubase: loudness (BS.1770 / EBU R128), true peak, spectrum, stereo image, timeline, A/B and reference comparison, masking per band, onsets for `quantize_audio`. |
| `source/music_analysis.cpp` | Analysis of notes without Cubase: chords, keys and modulations, timing and groove (`analyze_harmony`, `analyze_timing`, `transfer_groove`). Every result says how sure it is. |
| `source/macui.cpp` | Main-thread access while Cubase's export runs its modal loop, progress from the growing render file, and pressing the export dialog's cancel button. |
| `source/abi_resolver.cpp`, `source/cubase_abi.h`, `source/abi_fingerprints.inc` | Every Cubase internal the extension uses (vtable slots, field offsets, functions), located at run time by its code instead of fixed addresses ([robustness.md](robustness.md)). |
| `source/compat.cpp` | Which build runs, how each internal was found, and per feature whether it is verified, untested or unavailable (`cubase_status`, `diagnostics`, [compatibility.md](compatibility.md)). |
| `source/iids.cpp` | Interface ids of the VST3 and Cubase interfaces the extension uses. |
| `source/version.h` | The version (from `project(VERSION)` in `CMakeLists.txt`) and the project plug-in class category. |
| `source/projectplugin_iface.h` | Reconstructed declarations of the project plug-in interfaces. |
| `source/*.h` (pure logic) | Parts without Cubase, tested in `tests/unit_test.cpp`: which notes a call means (`note_selection.h`), whether a change set may be undone (`revert_plan.h`), variations, revoicing and take combining (`variations.h`, `revoice.h`, `takes.h`), automation shapes, mix setups and findings, delivery sets, batch time mapping (`time_batch.h`), what a save writes where (`save_plan.h`), the gain search of `tune_to_target` (`tune_search.h`), reading and writing MIDI files (`midi_file.h`), passage review (`review.h`), listening comparisons (`listening.h`), the project window choice (`window_choice.h`) and the verified builds (`verified_builds.h`). |
| `source/project_workflows.h` | Shared selection checks, project actions and mixer workflow logic. The command handler verifies focus and the selected tracks before toggling activation. |
| `companion/` | Optional setup and diagnostics utility for macOS and Windows. The [embedded editor](companion.md) owns permissions, change review, approvals and blind comparisons. |

## Threading

Cubase's object model is single-threaded. The HTTP server accepts connections on its own thread and handles
each request on a short-lived worker thread (at most 64 at once; nothing thrown leaves one, and none outlives the
extension: `terminate()` ends them while keeping the main queue running). Everything that touches Cubase runs on the **main thread**:

- `project_api` and `introspect` run their work through `onMain` (a synchronous dispatch to the main queue)
  inside `runGuarded`, which also catches `SIGSEGV`/`SIGBUS` raised by a bad call and turns it into an error.
- `host_bridge` posts the request to the main queue and waits for Cubase's callback (with a timeout).

The event watcher (`watch.cpp`) is one more thread. Cubase's change notification for the project only marks the
project dirty (on the main thread, nothing else); the watcher reads the project through `onMain` like a tool, once
it has been quiet for 400 ms, and never while a tool that changes the project runs. It also reads the transport
state (four times a second, one field), the mixer with inserts, sends, channel EQ and strip modules (one pass over the channels, every second while a client listens, otherwise every five) and
the selection (while a client listens); mixer and transport are left alone while a render runs. At shutdown `terminate()` keeps
the main run loop turning until the watcher has left, since the watcher may be waiting for the main thread right
then.

A tool call therefore blocks its HTTP request until Cubase has done the work. Typical calls take about 15 ms;
`export_mix` takes as long as the render.

A timer on the main dispatch queue stamps the time every 250 ms (`Introspect::mainThreadState`). When the stamp is
older than 10 s, the main thread is busy or blocked: a plug-in waiting for itself, a long export, Cubase loading. A
new call that needs it is then refused at once with the reason ("nothing was sent to it and nothing was
changed") instead of queueing behind it with no end, and `cubase_status` answers without the main thread
(`main_thread.responding`, `silent_s`, and `own_operation_s` while one of MCP for Cubase's own operations runs). A call
already waiting when the stall begins still waits: its work is queued and cannot be withdrawn safely. A call
waiting for the change lock behind it does not: it gets the same refusal. The watcher skips its passes while
Cubase renders or its main thread has been silent for a second, so it never holds the locks while it waits. The
timer stops with the last plug-in instance (Cubase may unload the code it points to); calls still running then are
cancelled, those of the handshake revisions included.

During a render Cubase's main thread runs the export loop, which pumps its progress dialog but not the main
dispatch queue. Run loop timers in the common modes do fire there, so `macui.cpp` reaches the main thread through
such a timer (`runOnMainAnyMode`). A `RenderWatch` thread beside each render reports progress from the growing WAV
file (Cubase writes the header first, then the samples in order: fraction = data bytes / (seconds × byte rate); the
file is the one in the folder reserved for a native export, otherwise the `audiopreview*` file among the process's
open files, since the project service names its path only at the end) and,
once the call is cancelled, presses the cancel button of the export dialog: the one window that became visible
after the render started, with exactly one button in its accessibility tree (`accessibilityPerformPress`, in
process, so no accessibility permission and no dependence on the button's language).

On Windows a posted message wakes the main thread, also inside Cubase's own message loops. `windows_ui.cpp` keeps two
lanes there (`job_lane.h`): calls, which run one at a time and never inside each other, and `runOnMainAnyMode`, which
also runs inside a call. The second is only for a look at the windows and an answer to a dialog. The export dialog is
the one new window while Cubase has disabled all its others, and gets a posted Escape. `import_audio` uses the same
way to confirm the question Cubase asks when the track it has just created becomes stereo (`own_question.h`); on macOS
that question is still the user's to answer.

## Edits and recovery

Editing tools on the project model build one `IProjectEdit` transaction, add their changes (insert, remove, set
start/end, set velocity, rename, insert or delete time) and commit it with a label such as `MCP: Noten schreiben`.
Cubase records this as one undo step, so `undo` (the `Edit/Undo` command) takes it back. Some calls take more
than one: `write_notes` that has to create a part first (the part, then the notes), `add_track` that creates the
group folder, MIDI copies and splits.

Mixer, recording and effect settings (`set_mixer`, `set_recording_setup`, `set_send`, `set_channel_eq`, `set_channel_strip`, `set_plugin_params`,
`set_insert`, `set_sidechain`, `load_preset`, `set_instrument`) are not undo steps in Cubase, and neither are
the locators or the tempo of a project whose tempo track is off.

So every call of a tool that can change the project returns `recovery` (`tools.cpp`, `recoveries()`):

- `undo_steps` is counted, not assumed: `ProjectApi::undoStepsRecorded()` increments on every committed
  transaction and every registered macro, and the dispatcher takes the difference across the call. Calls that can
  change the project run one at a time, so the count belongs to the call. A call that fails half-way names the
  steps it recorded in its error. For failed edits the server also includes
  `structuredContent.recovery` when available. `undo` counts committed steps. `unchanged` identifies
  a refusal before the change. `unknown` can include a `before` snapshot. Read back the project before
  retrying or deciding which changes to undo. A missing recovery field gives no assurance of rollback.
- Selective track cleanup keeps tracks with unrecognized content, other Track Versions, child tracks or
  incomplete channel checks. The overview reports unknown events by category and count. The summary
  includes those tracks even if no normal part supplies a time range.
- Before a mixer or effect change the dispatcher reads the values it is going to overwrite (`get_mixer`,
  `get_sends`, `get_channel_strip`, `get_plugin_params`, `get_inserts`) and returns the call that writes them back
  (`restore`). Parameters are restored by index and normalized value, so the plug-in's own text parsing plays no
  part.
- Replacing or removing a loaded plug-in, strip module or instrument loses its settings; nothing in Cubase's public
  surface lets the extension save and reload them. The project API refuses such a call unless it passes
  `discard: true`, and the result then lists what was lost. Loading the same plug-in again is not a replacement.
- `kind` sums it up: `undo`, `restore`, `partial`, `lost`, `unchanged` or `unknown` (`run_command`).

Pitch has no undoable setter in Cubase. `edit_notes` therefore replaces a note whose pitch or timing changes: it
removes the old note and inserts a new one in the same transaction. The new note has a new id.

## Ids

Tracks, parts and notes are addressed by ids such as `trk_7a0fe12a28`, `prt_...` and `note_...`. An id is
derived from the address of the object's interface in memory. It is stable while the object exists and is
re-resolved on every call by walking the project tree, so a stale id never dereferences freed memory; it just
fails with "unknown id". After undo, re-read ids. Tracks can also be addressed by 1-based index or exact name.

## Time

Cubase's internal times are seconds. The tools speak bars and beats:

- `TimeMap` is built for each call from the tempo track and the signature track (`GetMusicalTrack`), with
  tempo changes and time-signature changes.
- Input positions: bar number, `"bar.beat.sixteenth.tick"` (120 ticks per sixteenth, as in Cubase's display)
  or `"<seconds>s"`.
- Output positions use `bar.beat.sixteenth.tick`; note starts and lengths are beats (quarter notes).
- Pitch names follow Cubase: C3 = 60.

## Security

- The server listens on the loopback interface only.
- Requests with a non-local `Host` header or a non-local `Origin` (including `null`) are rejected with 403. This
  protects against DNS rebinding: a web page in a browser cannot drive Cubase through the local port.
- Requests a browser marks as coming from a page (`Sec-Fetch-Site: cross-site` or `same-site`) are rejected too,
  also from a web app served on this Mac. The content type must be exactly `application/json` (parameters
  allowed): `text/plain; x=application/json` is a form a page may send without asking.
- There is no authentication: every local process can use the endpoint, as with other local MCP servers.
- What each client may do is set by the user in `access.json` (`paused`, `observe`, `assist`, `full`; matched by
  the client's name), checked in `Tools::call` before every tool. No tool writes that file, and no tool writes
  into its folder (`outputFolderRefusal`). A client names itself, so a name alone only lowers rights below the
  default; a mode above it counts only with the key the file holds for that name (header `X-Cubase-MCP-Key`,
  `CUBASE_MCP_KEY` for the stdio bridge; compared in constant time). This holds against a client that reaches
  Cubase only through MCP; a program that can read the user's files can read the key too. `paused` also stops
  the delivery of events.
- Tools that write files into a folder the client names (`export_delivery` with `confirm`, `check_delivery` with
  its own `preview_folder`) count as changes for `observe`.
- The debug tools (`debug_inspect`, `raw_request`, `debug_runloop`, `debug_windows`, `debug_event`) can call arbitrary code in Cubase, read its windows or fake events. They are not listed and refused unless
  `CUBASE_MCP_DEBUG=1` is set for the Cubase process or `~/Library/Application Support/cubase-mcp/debug` is a
  regular file of the user's (a folder or a link does not count: a tool could make a folder), and even then only
  for clients in the mode `full`.
- Request bodies are limited to 16 MB each and 64 MB for all connections together; the names learned at
  `initialize` are kept for at most 512 connections.

## Testing

`cubase-mcp-testhost` runs the same MCP server code with Cubase stubbed out. `tests/protocol_test.py` checks the
transport, the JSON-RPC handling, the tool list and the error paths against it, or against the real extension
in Cubase. `tests/skills_test.py` checks the skills over MCP and the plugin package. `tests/stdio_test.py` checks the stdio bridge in both protocol eras and with no server running;
`tests/access_test.py` the access modes, `tests/events_test.py` the events (both with their own test host and a
temporary home folder), `tests/robustness_test.py` malformed and hostile input, `tests/audio_test.py` and `cubase-mcp-music-test` the analysis, `cubase-mcp-abi-test` the
resolver ([CONTRIBUTING.md](../CONTRIBUTING.md) lists all suites).
`tests/listen_helper_test.py` and `tests/listening_eval_test.py` check the skills' listening helper and the
listening evaluation, `tests/routing_eval.py check` the routing cases ([evaluation.md](evaluation.md)).
`scripts/gen_tool_docs.py` generates [tools.md](tools.md) from `tools/list`.
The editing tools themselves need a running Cubase: `tests/live_test.py` checks them there by what they do to the
sound. CI (GitHub Actions) runs everything that needs no Cubase on every push; see [release.md](release.md).
