# Compatibility

Use Cubase 16 on Windows 11 (x64 or native Arm) or macOS 15 and later (Apple silicon, native).
Install the [matching package](install.md#supported-versions). The Mac plug-in cannot load in Rosetta.
Both platforms resolve each dependency at runtime. A new build number alone does not disable a feature.
[Windows checks](windows.md#live-checks-with-cubase-16) and [runtime checks](robustness.md)
describe how to test changes to the host.

## What the extension reports

`cubase_status` and `diagnostics` name the Cubase edition that runs (`cubase.edition`: `pro`, `artist`,
`elements`, `ai`, `le`, or `unknown`), read from Cubase's application menu. Ask your assistant for `diagnostics`
(or look at `features` in `cubase_status`). Every feature has one of three
states:

| State | Meaning |
|---|---|
| **verified** | This Cubase build passed the live suite with this version of MCP for Cubase (table below). |
| **untested** | The required interfaces were found, but the embedded verification table has no entry for this exact host build, edition, extension version and source revision. A separate live run does not update an installed binary. |
| **unavailable** | Something the feature needs is missing or the read-only check failed. Its tools refuse to run instead of guessing; every other feature keeps working. The reason says what is missing. |

The features: reading the project, MIDI editing, expression maps and articulations, tracks, arrangement (time,
tempo, markers, automation, audio events), mixer (with sends and side-chains), effects (inserts, parameters,
channel strip, instruments), presets, rendering and analysis, transport (locators, undo, Cubase commands),
recording, project saves and events from Cubase (edits by hand, mixer, playback, selection).

The diagnostics report contains versions, the feature states, which internals were found and how, and how often
each tool was called and failed. It contains no project or track names, file paths, musical content, tool arguments
or error texts. Read it before you attach it to an issue.

## Cubase editions

Use `cubase_status` to check `cubase.edition` and `cubase.limits`. Pro, Artist and Elements
support the project plug-in. Expression Maps and note articulations require Pro.
Tempo and time signature edits can work even if the edition hides their tracks.
Verify individual features on your system before a session. AI and LE are unverified.

What an edition lacks is in the extension's edition table (`source/edition.h`): in Artist, Elements, AI and LE the
five Expression Map tools refuse with that reason, and `cubase_status` / `diagnostics` list the feature as
`unavailable` with it. With an unknown edition nothing is refused. `set_expression_map` also checks that Cubase kept
the map on the track: if not, it puts the previous map back, removes a map it created and reports an error.

The same table holds the editions' limits, from Steinberg's figures below; `cubase_status` reports them as
`cubase.limits` (insert slots and sends per channel, tracks per type, null for no limit). An insert slot or send the
edition does not have (insert slot 9 in Elements, send 5 in AI or LE) is refused, naming the edition; `get_inserts`,
`get_sends` and the searches for a free slot look only at the slots the edition has. `add_track` refuses a track past
the edition's limit for its type before Cubase is asked. With an unknown edition Pro's 16 insert slots and 8 sends
apply and the extension imposes no track count limit. Cubase can still refuse an operation.
Create Track Versions in Cubase before switching between them with `update_track`.

## Cubase 15 and 16

| Platform | Cubase 15 | Cubase 16 |
|---|---|---|
| Windows x64 | Diagnostic status only. Project editing is unverified. | Project plug-in |
| Windows on Arm | Unverified | Arm64X project plug-in and Arm64 bridge |
| macOS arm64 | Experimental opt-in insert | Project plug-in |

In Cubase 16, activate **MCP for Cubase** in the right zone. No insert is required.
Check `cubase_status.host_interfaces` before relying on host-specific
features. `IHostClasses` supplies project objects. The JSON service requires `IProjectPluginHost`
separately. A connection alone does not establish support for editing, transport or rendering.
See [Windows development](windows.md) for the stdio command and the live checks.

On macOS the experimental insert passes audio through by default. To opt in for a test session, quit Cubase
and launch its executable with `CUBASE_MCP_INSERT=1` in the environment. This lets a project
containing the insert start the existing HTTP server with its configured access mode. Use
`CUBASE_MCP_ACCESS=observe` as the default access mode for initial tests. The project plug-in keeps its existing activation
procedure. Rosetta, Nuendo and Cubase versions before 15 are outside this test matrix.

**Testing an edition with a Pro license:** hold Option while Cubase starts and pick the edition in the dialog
("Wählen Sie aus, welche Programmversion Sie starten möchten"; the choice is not remembered). Run the live suite
there and report the result with
[the compatibility form](https://github.com/johannhartmann/cubase-mcp/issues/new?template=compatibility.yml).

## Checked builds

These rows mirror the embedded verification records. They identify specific tests and do not limit
which builds can connect. Check `diagnostics` for the installed combination.

| Cubase | Build UUID (arm64) | macOS | MCP for Cubase | Commit | Sources | Date | Evidence |
|---|---|---|---|---|---|---|---|
| Pro 16.0.5.174 | 650CCC20-0E17-32CD-904B-E153A0F9B983 | 27.2 | 1.0.0 | `5b3656b` | `aae3fdc73e39` | 2026-12-15 | Live suite |
| Pro 16.0.5.174 | 650CCC20-0E17-32CD-904B-E153A0F9B983 | 27.2.1 | 0.9.0 | `2499a7a` | `46f16ef86094` | 2026-12-20 | Live suite |
| Pro 16.0.5.174 | 650CCC20-0E17-32CD-904B-E153A0F9B983 | 27.2.1 | 0.9.2 | `25f8263` | `5d5f1a738bd6` | 2026-12-20 | Live suite |

"Verified" holds for exactly the pair in a row: that Cubase build in that edition (the first column, "Pro 16.0.5.174")
with that build of MCP for Cubase, its version and its sources (a hash over `source/` without `source/verified_builds.h`,
which every build carries and `diagnostics` reports as `source_hash`). A newer MCP for Cubase on the same Cubase build,
also a development build under the same version number, reports the features as untested (naming the build that was
checked) until it is checked itself. So does another edition of the same build, and an edition the extension does
not recognise: every edition is the same program, so the build UUID alone does not tell them apart, but what they
offer differs.
To add a pair: build the candidate with its final version number, run the live suite with it in a new, empty
scratch project (it refuses any other project), take its sources from `scripts/source_hash.py` (or `diagnostics`),
then add the entry, with the edition `cubase_status` reported, to `kVerified` in
`source/verified_builds.h` (the one source the extension reports from) and the row here;
`scripts/check_compat_table.py` (run by `scripts/ci_tests.sh`) fails when they differ. Reports from users go through the
[Cubase version report](https://github.com/johannhartmann/cubase-mcp/issues/new?template=compatibility.yml) form.

## Checks that change the project

The live suite and the agent evaluation add tracks, write notes and change the mixer. They run only in a project
Cubase just created and that holds nothing but what the checks make themselves (`tests/scratch_guard.py`). A song
whose first bars happen to be silent is refused, because it has other tracks and parts.

## Hearing and seeing renders in an MCP client

`preview_audio` sends audio (WAV) or a picture (PNG) of a render only when asked: `media: true`. What arrives
depends on the client and the protocol version it agreed:

| Protocol | `result_mode: "mixed"` (default) | `result_mode: "content_only"` |
| --- | --- | --- |
| 2025-03-26 and later, 2026-07-28 | text, the audio or image block, `structuredContent` | compact text (the whole answer as one line of JSON) and the block |
| 2024-11-05 | text, the image block (audio: a note naming the render instead) | the same, without `structuredContent` |

- **Mixed** suits clients that show every content block. It stays the default, so existing clients see no change.
- **Content only** is for clients that keep either the structured content or the content blocks, and drop the
  media when structured content is present (issue #73).
- In content-only mode the text carries everything `structuredContent` would: the revision, scope, range, bar
  lines, loudness, peaks and onsets. `preview_audio` declares no output schema, so leaving `structuredContent`
  out keeps the MCP contract.
- A client that hands the raw tool result to code can take the block itself, with
  `result.content.find(b => b.type === 'audio')`, and needs neither option.
- Some clients drop an audio block without a word. So an audio excerpt is also saved as a file, named in `media.file`
  (the newest 50, in `~/Library/Caches/cubase-mcp/excerpts`): a client that passes sound files to the model hears it
  by opening that file. It is compressed (AAC, `.m4a`, 128 kbit/s), because such a client sends every file again with
  each request: Antigravity ends the turn with an error at 24 MiB, which seven WAVs of 20 s reach. The content block
  stays WAV.
- The extension never guesses a client from its name. The client, or the assistant following these notes,
  chooses the mode on each call.
- Both modes keep the same checks:
  - the opt-in;
  - the project and revision checks;
  - the size limit (`kPreviewMaxBytes`);
  - cancellation.
- `result_mode: "content_only"` without `media: true` is refused, because then there is no block to keep.

Whether a client really hands the audio to its model can only be shown in that client. Issue #72 tracks that
check. A `media.sent: true` in the answer means only that the extension sent the block.
In the validation by hand of 2026-12-18 ([evaluation.md](evaluation.md#validation-by-hand-against-cubase-2026-12-18))
the blocks were sent but reached the agent only as tool output, not as audio.
