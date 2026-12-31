# What MCP for Cubase can do

The tools an assistant gets, how changes come back, and the protocol details. The full reference with every
parameter is [tools.md](tools.md); the [README](../README.md) has the short version.

## How changes come back

| What changed | How it comes back |
|---|---|
| Notes, controllers, parts, tracks, arrangement, tempo, time signature, markers, automation | Cubase undo steps; the result counts them (`undo_steps`; `write_notes` that creates a part takes 2) |
| Volume, pan, mute, solo, routing, sends, channel EQ, strip modules, plug-in parameters, bypass, locators | Not in Cubase's undo history: the result holds the exact call that puts the old values back |
| Replacing or removing a plug-in, a strip module or an instrument | Its settings are lost for good: refused unless the call says `discard: true` |
| Recording a take | Undo removes the events. Audio files can remain in the project's Audio folder |
| Saving a project | Undo does not restore an overwritten file. Use `copy: true` on a saved project to keep a separate copy before editing |
| `run_command`, `project_view`, `set_selection` | Depends on the Cubase command: reported as unknown |

Changes are grouped into **change sets**: `begin_changes` / `end_changes` give a request like "make the chorus
punchier" a name, and every call outside a named set is a set of its own. `list_changes` shows what was changed, by
which client, with what recovery. `revert_changes` shows a plan first and takes a set back in one of two ways:
Cubase's undo, only when every undo step from the set's first one on is the set's own (no hand edit and no other
client's change in between), or selectively: mixer values are restored only where nobody changed them since, notes
the set wrote are deleted only if they are still exactly as written, and parts and tracks the set created only when
nothing else is left in them. A selective revert can be partial; the result says what it could not take back. Read
the plan before confirming.

**Access modes** decide what each client may do ([Security](permissions.md)): `paused`, `observe`, `assist` or `full`.
A refusal that names the mode is your decision; `cubase_status` shows each client its mode.

**Events:** every tool result tells the assistant what you did in Cubase since its last call: edits by hand (which
tracks, and which of its change sets they may affect), faders, mute and solo, inserts, sends, channel EQ and strip
modules, playback started or stopped, another project, a new selection. `wait_for_event` lets it wait for your next
edit or selection. Clients that support the MCP Events extension (SEP-3415) can subscribe instead. Details and
limits: [docs/events.md](events.md).

## Project and mixer workflows

**Find the right material first.** Ask “Which backing vocals in the Vocals folder are muted?” Use
[`find_tracks`](tools.md#find_tracks) to combine a name, type, direct parent folder, output, mute, solo or empty
filter. [`find_events`](tools.md#find_events) searches parts, audio events and MIDI notes on those tracks or
across the project. Give a cycle marker or a time range. Parts may overlap the range. Notes must start in it,
including the start and excluding the end. Use `kind: "note"` for pitch and velocity filters and pass note IDs
directly to `edit_notes`. Check the result count before acting on a limited list.

**Select and navigate.** Pass the returned track IDs in `tracks` or uniquely named part and event IDs in `parts`
to [`set_selection`](tools.md#set_selection). Explicit selection uses the [managed preset](install.md#selection-preset).
Resolve duplicate names before retrying. Check the resulting IDs and verify any requested palette color visually.
For `cycle_notes`, focus the MIDI editor. Both selection and [`project_view`](tools.md#project_view) use
[Cubase command access](permissions.md). Check a view action with `check_only: true` before changing zoom,
track order, folder folding or MixConsole visibility.

**Disable a track without muting it.** Select only audio, MIDI or instrument tracks in the same activation state.
Check `{"action":"toggle_disabled","check_only":true}`. Here `enabled` describes whether the selection qualifies.
`host_check_enabled` preserves Cubase’s own availability hint, which can be false in either state.
Run `{"action":"toggle_disabled"}` once and inspect the tracks in Cubase before repeating it.
Cubase switches the selection together. A second call can turn the tracks back on.

**Diagnose a silent channel.** [`trace_signal`](tools.md#trace_signal) follows the main output path and lists
sends separately. Check mute, solo, automation, faders and inserts along the route. Use `analyze_audio` or
a short render to check what actually reaches the mix.

**Keep the relative levels.** [`adjust_levels`](tools.md#adjust_levels) with
`{"tracks":["Lead","Double"],"volume_delta_db":-2}` lowers both faders by 2 dB. Silent or automated
faders and out-of-range levels need individual attention. To set the same value across channels, pass
`tracks` instead of `track` to `set_mixer`, `set_send`, `set_insert`, `set_channel_eq` or `update_track`.
Use 1–64 distinct tracks. A batch stops on the first failure. Inspect completed steps and their
recovery entries before retrying, especially for relative changes.

**Compare inserts before transferring settings.** Start with [`manage_inserts`](tools.md#manage_inserts)
and `{"action":"compare","track":"Lead","slot":1,"to_track":"Double","to_slot":1}`. Preview a
`copy`, `move` or `swap` by omitting `apply`. Review the destination, save a copy of the project and
use `apply: true` only after approval. Moving, swapping or overwriting requires `discard: true`.
Only exposed writable parameters and bypass transfer. Automation, side-chain routing and private state
such as loaded samples can be lost when an instance is replaced.

## What it can do

The catalog includes 105 public tools, including `sing_melody` when Omnivocal is installed.
Use `tools/list` to see what the running server offers. The [download catalog](https://johannhartmann.github.io/cubase-mcp/catalog.html)
lets you search tools and skills.
The [tool reference](tools.md) also lists five development tools that are disabled by default.

| Tool | What it does |
|---|---|
| `find_tracks`, `find_events` | Filter tracks, parts, events and individual notes |
| `set_selection`, `project_view` | Verify selections, navigate the project, fold folders and switch track activation |
| `trace_signal`, `adjust_levels` | Inspect the route to the output and offset faders together |
| `manage_inserts` | Compare, copy, move or swap exposed insert settings |
| `project_summary` | A short, bounded summary of a large project: length, tempo and meter changes, key (if the project has a key track), sections, tracks with content, selection, the section the user is in |
| `project_overview` | Tempo map, time signatures, all tracks with their parts |
| `analyze_harmony` | Chords (with inversions, confidence and alternatives) and key (candidates, ambiguity, modulations) estimated from the notes, apart from what the chord track says |
| `analyze_timing`, `transfer_groove` | How a MIDI or audio track sits against the grid (offsets, swing, drift, velocity per grid step), and moving notes onto another track's groove with a strength |
| `get_selection` | The parts, audio events and MIDI notes selected in Cubase, and the locators, so "these notes" can be edited by id |
| `get_notes` | Notes of a track, optionally in a range: pitch, position, length, velocity |
| `write_notes` | Write notes; `replace` rewrites a section; creates or extends parts as needed; `lyric` puts a syllable on a note, which Omnivocal sings |
| `edit_notes` | Change pitch, velocity, position or length of notes; delete notes |
| `create_variations` | Propose, hear and keep variations of a MIDI part (also revoicing and combining takes) |
| `get_controllers`, `write_controllers` | MIDI CC, pitchbend and aftertouch of a track |
| `quantize_notes`, `humanize_notes` | Quantize (with strength and swing) or humanize notes in a range, or exactly the selected notes |
| `quantize_audio` | Tighten an audio track: find the attacks, slice its audio events there and move the slices to a grid (or only report the timing) |
| `get_chords_and_keys`, `write_chords`, `follow_chord_track` | Chord track and key signature events; write native chords; make tracks follow the chord track |
| `get_arranger`, `write_arranger`, `write_arranger_chain` | Arranger sections and chains (play orders), arranger mode |
| `get_expression_maps`, `set_expression_map`, `delete_expression_map`, `get_articulations`, `set_articulations` | Expression maps and articulations on notes |
| `add_track`, `duplicate_track`, `update_track` | Add (MIDI, instrument, audio, folder, group or FX channel), copy with parts, channel and sound, rename, move into folders, delete tracks or switch their Track Version |
| `get_mixer`, `set_mixer` | Volume, pan, mute, solo and output routing (to groups or buses) of tracks and groups, audible right away |
| `get_recording_setup`, `set_recording_setup` | Prepare a recording: arm tracks, choose inputs, monitoring, metronome and count-in; says what is still missing |
| `list_plugins`, `get_inserts`, `set_insert`, `set_instrument` | Insert effects and instruments: load, bypass, remove |
| `list_presets`, `load_preset`, `audition_sounds`, `find_similar_sounds` | Browse the MediaBay's presets, load one, hear a phrase with other sounds, find sounds like a reference |
| `sing_melody` | Offered only when Omnivocal is installed (there is none for Windows on Arm): sings a melody with lyrics (English or Japanese) |
| `get_plugin_params`, `set_plugin_params` | Read and set plug-in and instrument parameters (values or text such as `-12` dB or `On`) |
| `capture_mix_setup`, `apply_mix_setup` | Save channel chains and sends as a mix setup, compare or apply it elsewhere |
| `get_sends`, `set_send` | Sends to group/FX channels: destination, level, pre/post, on/off |
| `set_sidechain` | Feed a compressor's or gate's side-chain (insert or channel-strip module) from other tracks, e.g. kick ducks bass |
| `list_automation_targets`, `get_automation`, `write_automation`, `automation_gesture` | Automation of volume, pan, mute, send levels and plug-in parameters; delay throws, reverb swells, filter rises |
| `get_markers`, `write_markers` | Markers and cycle markers (song sections) |
| `edit_time` | Insert time, cut a section out, or clear it, across all tracks |
| `create_part`, `edit_arrangement` | Create empty (named) MIDI parts; move, copy (also onto another track), duplicate, split or delete MIDI parts and audio events |
| `update_events` | Rename and trim parts and audio events; mute; volume, fade-in/out, pitch (transpose, fine-tune) and realtime time stretch of audio events |
| `set_tempo`, `set_time_signature` | Tempo of the song or a section (also ramps); time signature changes |
| `get_channel_strip`, `set_channel_eq`, `set_channel_strip` | Channel EQ, gate, compressor, saturation, limiter |
| `import_audio` | New audio track with WAV/AIFF files at given positions |
| `save_project` | Check the destination with `dry_run: true`. Supply a name on first save. Later saves update the active file. A copy keeps the original open |
| `import_midi` | A MIDI file (.mid) with note-aligned lyrics onto new tracks or an existing one, on request with its tempo and time signatures; a preview says what is in it |
| `export_midi` | Notes, lyrics and controllers of the project or a passage as a MIDI file (.mid) with tempo and time signatures, for other programs or notation |
| `export_mix` | Render a range of the mix (or of some tracks: a stem, or an arranger chain) to a file to listen to |
| `render_contexts` | The same passage as full mix, solo and mix-minus views, sample-aligned, ready to preview |
| `preview_audio` | Part of a render (or an approved reference) as an audio excerpt, waveform or spectrogram, on request (`media: true`) |
| `map_project_time` | Many times (onsets, releases from a recording) to bars and beats against the tempo map, ramps included |
| `analyze_audio` | Render and measure a range: loudness (LUFS, range), true peak, RMS, frequency bands, stereo image, per-bar timeline; A/B comparison with an earlier render |
| `measure_render_variation`, `watch_sound`, `audition_takes` | How much renders vary on their own; a sound before and after a tweak; blind auditions of takes |
| `compare_tracks` | Render each of several tracks alone and compare them per frequency band: who leads which band, where tracks mask each other |
| `compare_reference`, `compare_structure` | A section against a reference recording (loudness, tonal balance, dynamics, stereo); the song form against a reference's |
| `review_mix`, `try_mix_experiment`, `tune_to_target` | Places in the mix worth listening to; a measured, reversible change on a passage; one level tuned to a measured target |
| `review_passage` | Opt-in review of a new recording or an edited passage |
| `export_delivery`, `check_delivery` | A delivery set of named versions with the same range, measured; codec previews |
| `locators`, `transport` | Locators; play/stop/record/cycle; read and move the project cursor |
| `undo` | Undo or redo edit steps |
| `begin_changes`, `end_changes`, `list_changes`, `revert_changes` | Name a group of changes, see what was changed by whom, take a group back while keeping later edits |
| `get_events`, `wait_for_event` | What happened in Cubase since a cursor; wait for the next such event |
| `run_command`, `list_commands` | Any Cubase command from the Key Commands catalogue (quantize, split, …) |
| `cubase_status`, `diagnostics` | Connection, access mode, build and how each internal was found; per feature whether it is verified on this build |

Full reference with all parameters: [docs/tools.md](tools.md).

Positions are bars (`9`, `9.5`), `"bar.beat.sixteenth.tick"` (`"5.3.1.0"`), seconds (`"12.5s"`) or markers
(`"marker:Chorus"`); note starts and lengths are beats; pitches are MIDI numbers or names (C3 = 60). Example
`write_notes` call:

```json
{
  "track": "Bass",
  "start": 9,
  "mode": "replace",
  "length": 4,
  "notes": [
    {"pitch": "C2", "start": 0,   "length": 1},
    {"pitch": "G1", "start": 1,   "length": 0.5},
    {"pitch": "A#1", "start": 1.5, "length": 0.5, "velocity": 90},
    {"pitch": "F1", "start": 2,   "length": 2}
  ]
}
```

### Protocol

The endpoint speaks MCP's Streamable HTTP transport in both protocol eras: the stateless revision 2026-07-28
(`server/discover`, version and standard headers per request) and the `initialize` handshake of 2024-11-05 to
2025-11-25. Renders report progress when the request carries a progress token (the answer then becomes an SSE
stream of `notifications/progress`, ending with the result), and they can be cancelled: in 2026-07-28 by closing
the response stream, before that by `notifications/cancelled`. A cancelled render stops in Cubase within about a
second and leaves no file behind.

The [Agent Skills](skills.md) are served too (Skills extension, SEP-2640: `skills/list`, `skills/get`), each file
as a resource `skill://<skill>/<path>` for `resources/list` and `resources/read`.
