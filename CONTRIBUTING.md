# Contributing to MCP for Cubase

Thanks for helping. Most of the code can be built and tested without Cubase: the MCP server, the protocol, the
audio analysis and the stdio bridge all run in a test host. Only the editing tools themselves need Cubase 16 (tested with Pro, Artist and Elements).

Where things are going: the [roadmap](https://github.com/johannhartmann/cubase-mcp/issues/1). How the pieces fit
together: [docs/architecture.md](docs/architecture.md). How the Cubase internals were found and are located at run
time: [docs/internals.md](docs/internals.md), [docs/robustness.md](docs/robustness.md).

See [SDK integration](docs/sdk-integration.md) for registry changes, header generation and upstream checks.

See [CI and release checks](docs/ci.md) for required checks, artifact reports and live evidence.

## Setup

For Windows development, see [Build and test the Windows project plug-in and MCP server](docs/windows.md).
Keep project logic in the shared sources. The standalone test host below builds on macOS.

You need a Mac with Apple silicon, the Xcode Command Line Tools (`xcode-select --install`), CMake 3.25 or newer
and Python 3 (the tests use only the standard library). Ninja is optional.

```bash
git clone --recurse-submodules https://github.com/johannhartmann/cubase-mcp.git
```

```bash
cd cubase-mcp && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --config Release
```

This builds the extension (`build/VST3/Release/CubaseMCP.vst3`), the stdio bridge, the test host, the ABI test,
the music analysis test and the unit test (`build/bin/Release/`).

### Git hooks

```bash
scripts/install_hooks.sh
```

This points Git at `.githooks` (no extra tools needed; YAML is checked with the Ruby that ships with macOS):

- **pre-commit** runs `scripts/precommit.sh` on the staged files, in about a second: whitespace and conflict
  markers, YAML (workflows need `runs-on` and steps that run something), shell and Python syntax, JSON and
  plists, Agent Skills front matter, the compatibility table, and files that never belong in the repository
  (keys and certificates, Cubase projects, anything over 2 MB). CI runs the same checks over every file.
- **pre-push** runs `scripts/prepush.sh`. It builds and checks the regression profile offline.
  Only a successful matching local run of all offline groups can be reused.
  Packaging and the installer test stay in CI.

Skip a hook once with `--no-verify`, the pre-push tests with `CUBASE_MCP_SKIP_PREPUSH=1`.

## Without a Mac: the portable tests

The musical analysis and the host-independent logic of the server (which notes a call selects, track references,
window choice) build with any C++17 compiler and CMake, on Linux or Windows too, without the VST3 SDK submodule,
Apple frameworks or Cubase:

```bash
git clone https://github.com/johannhartmann/cubase-mcp.git && cd cubase-mcp
```

```bash
cmake -S tests/portable -B build-portable && cmake --build build-portable && ctest --test-dir build-portable --output-on-failure
```

CI runs them on Linux and Windows. New regressions of logic that does not need Cubase belong there: put the logic in a header or
source file without Cubase or Apple dependencies (like `source/note_selection.h`) and test it in `tests/unit_test.cpp`.

## Local test profiles on macOS

Run from the repository root. Without a live flag no profile edits a project.

| Command | Offline | With `--live` |
| --- | --- | --- |
| `python3 scripts/test_profile.py fast` | 12 quick groups | Scratch import, stereo, tempo rollback, multi-track rollback and build identity |
| `python3 scripts/test_profile.py regression` | All offline groups, with exact local reuse | Core scenarios and affected areas since `origin/main`, then protocol and companion |
| `python3 scripts/test_profile.py full` | All offline groups, always fresh | Standard live suite, audio and instrument load tests, protocol and companion |

For live testing, start Cubase with the current source build and a new empty 48 kHz, 120 BPM,
4/4 project at bar 1 in a disposable folder. Prepare the companion once with
`scripts/build_companion.sh` or pass `--companion PATH` to an existing companion-live-test.
The load tests use Retrologue and briefly play audio. All project operations use MCP for Cubase.
Saving and microphone recording remain opt-in. The full run includes the focused tests once.
A live failure stops later phases. Use `--live-only` for prebuilt clients after offline testing.
Use `--base REV` to select the comparison revision for regression. Unmapped changes and central
project or watcher changes select full live coverage. Pass `--fresh` to force fresh offline tests.
CI always runs its existing independent groups. Local receipts are never used for live results.

Logs go into a new directory below the selected build directory. `seconds.json` holds wall time
per command. `timings.json` holds live phase times, request counts and elapsed seconds per tool.
Concurrent requests overlap. Do not sum tool times to estimate wall time.
A new receipt requires matching inputs before and after the entire offline suite, including
sources, fixtures, SDK code and build files, native binaries, build configuration, test-relevant
environment and toolchain. Inventory documentation read by tests is included; unrelated reports,
SDK documentation and shell display settings do not invalidate the receipt.
A mismatch or missing evidence requires a fresh run. The repository hooks still run syntax
and compatibility checks. If Ninja reports a truncated dependency log and keeps recompiling,
back up its metadata, run `ninja -C build -t recompact` with no build in progress, then compare
two consecutive builds. A fresh build directory is a useful independent baseline.

## Tests that need no Cubase

Tool definitions, schemas, effect contracts and recovery registration live together in
`source/tool_catalog.cpp`. Add the handler to the appropriate shared module:
`tool_music.cpp` for harmony, groove and variations; `tool_audio.cpp` for rendering,
listening and auditions; `tool_delivery.cpp` for delivery sets and codec checks.
`tool_access.cpp` owns access-file reading and policy decisions. Both the extension
and the protocol test host build the same module list. Argument shape and bounds
are checked recursively by `tool_arguments.h`; handlers check musical/domain rules.
The portable `tool-schema` CTest compiles that validator and the real catalog with
inert handlers generated from their declarations. Add compatibility cases in
`tests/tool_schema_test.cpp` when changing schemas, including existing shorthand
forms and invalid inputs. It does not call Cubase.

On macOS, companion registration invokes the installer's `connect-clients` script.
Use `ProcessRunner` for subprocess checks so both pipe I/O and process exit have a
deadline. Connection checks prove HTTP/stdio reachability; assistant registration
has its own status. On Windows, `Cubase MCP.exe --audio-check REPORT` additionally
tests the actual output driver with silent samples, pause/resume and paused CPU use.

```bash
scripts/ci_tests.sh build test-results
```

It runs, against a test host on port 7799 (third argument to change it), and writes one log per suite:

| Suite | Checks |
|---|---|
| `cubase-mcp-abi-test` | the resolver that finds Cubase's internal methods, on recorded code samples |
| `tests/protocol_test.py` | MCP transport, both protocol eras, JSON-RPC errors, the tool list, honest descriptions |
| `tests/audio_test.py` | `analyze_audio` against reference signals it generates itself (EBU Tech 3341/3342 loudness, true peak, file formats, spectrum, comparison); there are no binary fixtures |
| `tests/scratch_guard_test.py` | the check that refuses to run the live tests on anything but a disposable scratch project |
| `cubase-mcp-music-test` | chord, key, percussion and groove analysis on constructed note lists (inversions, relative keys, modulation, swing, missing beats) |
| `cubase-mcp-unit-test` | host-independent logic of the server: which notes a call selects (an empty list never means all, stale ids refuse the call), track references (shared names refused), which window is a project's project window |
| `tests/stdio_test.py` | the stdio bridge in both protocol eras and with no server running |
| `tests/access_test.py` | access modes from `access.json` (own test host with a temporary HOME, port + 1): every mode, consent in assist, per-client prefixes, pause, a broken file or values of the wrong type, HTTP and stdio |
| `tests/events_test.py` | events (own test host with a temporary HOME, port + 2): `since_your_last_call`, `get_events`, `wait_for_event`, the Events extension (`events/list`, `events/poll`, `events/stream` with replay, heartbeat, pause), cursors, filters, the stdio bridge |
| `tests/robustness_test.py` | hostile input (own test host, port + 3): JSON-RPC fields of the wrong type, invalid UTF-8 in headers, broken chunked bodies, deep nesting, clients that vanish mid-answer, too many connections, audio files that lie about their size; the host must keep answering. `--attach PORT` runs it against a running Cubase |
| `tests/connect_clients_test.sh` | the installer's `connect-clients` script (connect, disconnect, status) against stand-in clients in a throwaway home folder |
| `scripts/check_compat_table.py`, tool docs | the compatibility table, and that [docs/tools.md](docs/tools.md) equals what `tools/list` generates |
| `tests/media_test.py` | previews of renders, render variation baselines and blind auditions (own test host with a temporary HOME, port + 5) |
| `tests/edition_test.py` | what Artist and Elements lack is refused with the edition named, and only that (port + 7) |
| `tests/skills_test.py` | the skills over MCP and in the plugin package; `cubase-tool-guide` against `tools/list`; every skill description has a routing rule (port + 8) |
| `tests/listen_helper_test.py`, `tests/listening_eval_test.py` | the listening helper and the listening evaluation's fixtures, scorer and runner |
| `tests/routing_eval.py check` | the routing cases, scorer and runner ([evaluation.md](docs/evaluation.md#routing-the-right-skill-and-the-first-tool)) |
| `tests/song_tool_test.py`, `tests/song_pilot_test.py` | the song folder script of `cubase-song-session` and the songwriting pilot runner |
| `tests/audio_delivery_test.py` | the audio delivery probe |

CI runs the same script on every push and pull request, then packages the release files and checks them
(`scripts/package_release.sh`, `scripts/verify_release.sh`) and tests the installer in a throwaway home folder.

The macOS setup utility builds with `scripts/build_companion.sh` and `build/companion/companion-core-test` tests its
core (states, `access.json`, client configurations, blind choices, render revisions and rollback);
CI runs both, and `tests/installer_test.sh dist` after packaging. `"build/companion/Cubase MCP.app/Contents/MacOS/Cubase MCP" --snapshot DIR`
renders the menu and take-back views, every Settings tab, the setup and the blind comparison window in
simulated states in English and German. It also checks sidebar navigation and
renders Permissions in the seven other languages. Run
`scripts/companion_snapshot_check.sh` to validate the results.

### Interface translations

The original English and German strings are in Swift, C#, Objective-C++ and
the installer sources. Additional translations live in
`packaging/ui-languages.json`. Both companion builds include this file.
Run `python3 scripts/ui_languages.py` after editing it to regenerate the editor
and installer resources. Review the generated diff, then run
`python3 scripts/ui_languages.py --check`. The catalog uses English keys.
Keep format placeholders in their original order, including Inno Setup line
breaks. Review permission and recovery warnings with a fluent speaker.
The public guide is English only. Its legacy URLs redirect to the corresponding
section of the English page.

## Tests that need Cubase

Use a **scratch project**: an empty project in a folder of its own, never saved. Cubase keeps nothing of it after
you close it without saving. Never run the suites in a real song: they add and delete tracks and change the mixer.

1. Install your build and restart Cubase (Cubase loads extensions at start):

   ```bash
   ditto build/VST3/Release/CubaseMCP.vst3 ~/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3
   ```

2. Create an empty project and activate **MCP for Cubase** under Project Plug-ins (right zone).
3. Run the live suite on a disposable empty project at 120 BPM. Keep Cubase in front.
   The runner checks MCP readbacks, audio, cancellation and recovery. It verifies the original tracks,
   mixer, tempo, markers and locators after cleanup. Do not count individual log lines as scenarios.
   The SCENARIOS and OPTIONAL GAPS records distinguish missing capabilities from failures.
   --only accepts exact scenario IDs separated by commas. An unknown ID fails before project edits.
   --test-instrument selects the controlled Test Keys fixtures. Standard runs use installed Steinberg
   content. --require-all rejects optional gaps, including missing debug support. Recording and saving
   are separate explicit --only scenarios. Editor choices and reference approvals are never forged
   on a live installation. Test their file protocols only in a temporary test-host home.

   ```bash
   python3 tests/live_test.py
   python3 tests/live_test.py --only=stereo_import,export_midi
   ```

   Offline reports are grouped by product, inventory and evaluation in results.tsv. The evaluation
   group tests the scoring tools and runners. Assessment of a real model is a separate experiment.

4. The protocol test also runs against the real extension:

   ```bash
   python3 tests/protocol_test.py http://127.0.0.1:7720/mcp
   ```

5. The companion's read-only connection and workflow checks against running Cubase (HTTP, stdio,
   change history and blind-decision records; the project is not edited):

   ```bash
   scripts/build_companion.sh && build/companion/companion-live-test build/bin/Release/cubase-mcp-stdio
   ```

6. Close the project with **Don't Save**.

### Agent evaluation (optional, costs model usage)

`tests/agent_eval.py` hands 29 musicians' requests to Claude Code with only the MCP for Cubase tools and checks the
result in Cubase. Run it before you change tool descriptions or merge tools; compare success, tool calls and errors
with the previous run. It needs a signed-in Claude Code CLI and spends model usage (`--max-budget` caps each task):

```bash
python3 tests/agent_eval.py --model sonnet --out eval.json
```

### Songwriting pilot (optional, costs model usage)

`tests/song_pilot.py` runs three methods with the same budget on twelve briefs (three each starting from a sentence,
a hummed motif, a backing track and finished words): a direct draft without skills, the existing skills one after
another, and the variant comparison of `cubase-song-session`. Every run gets its own bars and tracks in one disposable
project, a fresh folder with only its method's skills, and must leave a sung hook. Per method it counts failures,
lock violations, sung lines against the budget, usable demos, time per usable demo and really different ideas.
Per brief the three hooks go into a blind audition with an identical and a level-only control and a second round in
another order; you pick in the Cubase editor’s blind comparison window, and `report` shows the choices, whether a preference
followed the place and whether the controls held. Any agent client that loads Agent Skills and calls MCP tools works
(`CUBASE_MCP_EVAL_AGENT`, a JSON list with `{dir}` and `{prompt}`, as for `tests/listening_eval.py`). The
hooks are sung by Omnivocal, whose terms of use have to be accepted once in its window:

```bash
python3 tests/song_pilot.py run --out pilot --briefs s1,v1,t1,g1
```

```bash
python3 tests/song_pilot.py report --out pilot
```

The twelve briefs are for finding faults; a comparison worth reporting needs further briefs no method was tuned on.
Close the project with **Don't Save**.

## Changing tools

- Offer a musical API: positions in bars and beats, pitches by name, ids from `project_overview`. Do not pass
  Cubase's internal methods through.
- Every change reports how to take it back (`recovery`, see [architecture.md](docs/architecture.md#edits-and-recovery)).
  A new editing tool either goes through edit transactions (counted undo steps) or gets an entry in `recoveries()`
  beside the tool handler that reads the old state first, and attach it to the definition in
  `source/tool_catalog.cpp`. A change that loses settings must require `discard: true`.
- Descriptions say what a tool does and what it does not; the agent sees nothing else.
- Regenerate the tool reference:

  ```bash
  CUBASE_MCP_DEBUG=1 build/bin/Release/cubase-mcp-testhost 7799 &
  ```

  ```bash
  python3 scripts/gen_tool_docs.py http://127.0.0.1:7799/mcp > docs/tools.md
  ```

## Changing skills

The skills are in `.agents/skills/` ([docs/skills.md](docs/skills.md)); they are compiled into the extension, so
rebuild before `tests/skills_test.py`.

- Follow the [Agent Skills](https://agentskills.io/specification) format, written for any client; no person's name.
- The description says what the skill is for ("Use when …") and ends with what it is not for and the skill to use
  instead ("Not for … (use cubase-…)"), within 1024 characters.
- Name `cubase-tool-guide` (and `cubase-listening`, when the skill judges sound) in `compatibility`, and add the
  skill to the hand-over table of `cubase-tool-guide`. A tool that is added to the server goes into its tables too.
- Add a case to `tests/listening_eval_cases.json` (a skill that judges sound) and to `tests/routing_cases.json`,
  and a row to [docs/skills.md](docs/skills.md).

## Interface discovery for interoperability

Start with the [public SDK](docs/sdk-integration.md). If a needed operation is undocumented,
record the interface, the required call contract and the evidence for it. Distinguish observations
from verified behavior. Write independent integration code and keep host binaries and decompiler
output out of contributions.

See the [research guide](docs/research/README.md) for the offline ABI generators, manual research tools and historical observations.

- Only call a native method after verifying its identity, signature, object lifetime and calling convention.
  An incorrect call can crash Cubase and damage an open project.
- New internals are located by fingerprints (`tools/abi/macos/gen_abi_fingerprints.py`, `source/abi_resolver.cpp`), not by
  fixed addresses, so they survive Cubase updates. `cubase_status` shows how each one was found.
- The debug tools (`debug_inspect`, `raw_request`, `debug_runloop`, `debug_event`) are for this work only and are off unless enabled
  ([internals.md](docs/internals.md#8-debug-tools)).

## Pull requests

- One topic per pull request; say which tests you ran (CI covers the ones without Cubase; name the live checks you
  ran in Cubase and the Cubase build).
- Run `scripts/install_hooks.sh` once; the hooks run the checks CI runs first.
- Update `CHANGELOG.md` under an `Unreleased` section and the docs the change touches.
- By contributing you agree that your contribution is licensed under the [Apache License 2.0](LICENSE).

## Good places to start

These need no new Cubase internals and can be worked on independently:

- Tests and docs: more reference signals in `tests/audio_test.py`, clearer tool descriptions measured with the agent evaluation

These require further interface research ([docs/internals.md](docs/internals.md)):

- The cursor position for transport events, and plug-in parameter changes by hand: Cubase sends no
  change notification for them; `IProjectNotification` and `IEventHookRegistry` are unexplored (internals section 6b)

## Questions and reports

Use [GitHub Issues](https://github.com/johannhartmann/cubase-mcp/issues/new/choose): there are forms for regressions,
Cubase compatibility reports and musical feature requests. Security problems: see [SECURITY.md](SECURITY.md).
