# Compatibility

For Windows x64, see [Cubase 15 and 16](#cubase-15-and-16) and the [Windows live results](windows.md#cubase-pro-16010208-on-windows-11-x64).

The macOS build needs **Cubase 16 on macOS 15 or later with Apple silicon**, Cubase running natively (under Rosetta
Cubase loads only x86_64 plug-ins, and the extension is arm64 only; so are its fingerprints, taken from the arm64
slice). It is not pinned to a Cubase build: it finds the
internals it needs by their code in whatever build runs ([robustness.md](robustness.md)). After a Cubase update,
features keep working unless Cubase changed exactly what they need; only those features stop, with a reason.
It is tested with Cubase Pro; for the other editions see [Cubase editions](#cubase-editions).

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

MCP for Cubase checks no edition, and since Cubase 14 every edition is the same program (`Cubase 16.app`, one
installer; the license decides which edition starts). The internals the extension looks for are the same in every
edition: all 190 the live suite uses were found in Pro, Artist and Elements. `cubase_status` names the edition that
runs (`cubase.edition`).

**Measured on 2026-12-18** with Cubase 16.0.5.174 (arm64), MCP for Cubase 1.0.0 at 2c3d818, the full live suite in a
new empty project per edition (Artist and Elements started from a Pro license, see below):

| | Pro | Artist | Elements | AI / LE |
|---|---|---|---|---|
| Extension loads, edition detected | yes | yes | yes | not tested; Steinberg does not list the right-zone integrations (Illugen) for them |
| Live suite | all pass | 549 ok, 7 failed; at 05750fc: 555 ok, 0 failed (the suite expects the refusals) | 540 ok, 9 failed; at 05750fc, with the edition refusals and the stretch correction: 557 ok, 0 failed (the suite expects the refusals) | not tested |
| Expression Maps and articulations (`get_expression_maps`, `set_expression_map`, `delete_expression_map`, `get_articulations`, `set_articulations`) | work | **do not work**: `set_expression_map` creates the map but the track keeps none (the result says `"map": null`), so every articulation tool then finds no map | **do not work** (as in Artist) | |
| Tempo changes, ramps and time signature changes (`set_tempo`, `set_time_signature`) | work | work | **work**, although Elements shows no tempo or signature track | |
| Arranger track and chains, chord track and Follow Chord Track, side-chains, inserts, sends, channel strip, automation, rendering, listening, export, revert, events | work | work | work | |
| `quantize_audio` | attacks within 0.05 ms of the grid (0.4 ms before the measured correction) | as in Pro (0.4 → 0.0 ms) | 0.0 ms after one correction pass (1.6 ms before: Elements stretches the slices differently) | |

What an edition lacks is in the extension's edition table (`source/edition.h`): in Artist, Elements, AI and LE the
five Expression Map tools refuse with that reason, and `cubase_status` / `diagnostics` list the feature as
`unavailable` with it. With an unknown edition nothing is refused. `set_expression_map` also checks that Cubase kept
the map on the track: if not, it puts the previous map back, removes a map it created and reports an error.

The same table holds the editions' limits, from Steinberg's figures below; `cubase_status` reports them as
`cubase.limits` (insert slots and sends per channel, tracks per type, null for no limit). An insert slot or send the
edition does not have (insert slot 9 in Elements, send 5 in AI or LE) is refused, naming the edition; `get_inserts`,
`get_sends` and the searches for a free slot look only at the slots the edition has. `add_track` refuses a track past
the edition's limit for its type before Cubase is asked. With an unknown edition Pro's 16 insert slots and 8 sends
apply and the number of tracks is not limited. Checked live on 2026-12-18 (16.0.5.174): in Elements and Artist the five Expression Map tools
refuse and `cubase_status` gives the edition's limits; in Elements insert slot 9 is refused, and of 17 group channels
the 17th is refused.

Not covered by the suite: creating Track Versions (only Cubase's UI does that; Steinberg lists them for Pro and
Artist), and whether Cubase itself enforces the smaller editions' limits the same way (the extension refuses
before Cubase is asked). Steinberg's figures: Elements has 48 audio, 64 MIDI and 24 instrument
tracks, 8 insert slots, 8 sends and 16 group channels; AI has 32, 48 and 16 tracks, LE 16, 24 and 8, both with 4
insert slots, 4 sends and 8 groups; Pro and Artist have unlimited tracks and 16 insert slots, Artist 32 groups and
8 sends. Groove Agent SE and HALion Sonic, which the demo song uses, are in every edition; Elements has no Drum
Machine.

## Cubase 15 and 16

| Platform | Cubase 15 | Cubase 16 |
|---|---|---|
| Windows x64 | Pro 15.0.40.324, read-only status through a diagnostic insert. The setup wizard skips 15 | Pro 16.0.10.208, project plug-in with the shared MCP tool set. See [live coverage and limits](windows.md#cubase-pro-16010208-on-windows-11-x64) |
| macOS arm64 | Experimental opt-in insert, live verification pending | Existing project plug-in and full MCP tool set, see the verified builds below |

In Cubase 16, activate **MCP for Cubase** in the right zone. No insert is required.
Check `cubase_status.host_interfaces` before relying on host-specific
features. `IHostClasses` supplies project objects. The JSON service requires `IProjectPluginHost`
separately. A connection alone does not establish support for editing, transport or rendering.
See [Windows development](windows.md) for the stdio command and the live checks.

On macOS the new insert passes audio through by default. To opt in for a test session, quit Cubase
and launch its executable with `CUBASE_MCP_INSERT=1` in the environment. This lets a project
containing the insert start the existing HTTP server with its configured access mode. Use
`CUBASE_MCP_ACCESS=observe` as the default access mode for initial tests. The project plug-in keeps its existing activation
procedure. Rosetta, Nuendo and Cubase versions before 15 are outside this test matrix.

**Testing an edition with a Pro license:** hold Option while Cubase starts and pick the edition in the dialog
("Wählen Sie aus, welche Programmversion Sie starten möchten"; the choice is not remembered). Run the live suite
there and report the result with
[the compatibility form](https://github.com/johannhartmann/cubase-mcp/issues/new?template=compatibility.yml).

## Checked builds

Development builds before the first release (0.9.0) carried the version number 1.0.0; the commit and the sources tell
them apart.

| Cubase | Build UUID (arm64) | macOS | MCP for Cubase | Commit | Sources | Date | Evidence |
|---|---|---|---|---|---|---|---|
| Pro 16.0.5.174 | 650CCC20-0E17-32CD-904B-E153A0F9B983 | 27.2 | 1.0.0 | `5b3656b` | `aae3fdc73e39` | 2026-12-15 | `tests/live_test.py`: 229 checks, 0 failures (every editing tool checked by its sound, recovery of every kind of change, events: no tool edit, mixer change or playback taken for the user's; one earlier run had a single undo-of-automation render at the old level, not reproduced in four repeats); edits by hand, mute by hand, play and stop by hand, selection, project open and close checked as events, also a switch to a second project and back with the change notification removed and its reference released; revert of two changes to one channel, write_notes replace over two parts, a tempo ramp against Cubase’s own positions in seconds, exact mixer and EQ restores; a revert removing the automation lane its call created (undo brings it back), `remove_lane` with undo; a hand undo and redo in Cubase (by menu) made a revert delete the written notes instead of undoing; protocol and stdio tests against the extension; `companion-live-test`: 17 checks, 0 failures (with `events/stream`) |
| Pro 16.0.5.174 | 650CCC20-0E17-32CD-904B-E153A0F9B983 | 27.2.1 | 0.9.0 | `2499a7a` | `46f16ef86094` | 2026-12-20 | `tests/live_test.py`: 586 checks, 0 failures, 0 warnings; protocol test against the extension |
| Pro 16.0.5.174 | 650CCC20-0E17-32CD-904B-E153A0F9B983 | 27.2.1 | 0.9.2 | `25f8263` | `5d5f1a738bd6` | 2026-12-20 | `tests/live_test.py`: 662 checks, 0 failures, 0 warnings; protocol test against the extension |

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
