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

**Organize a session.** Use [cubase-organize-project](../.agents/skills/cubase-organize-project/SKILL.md)
for requests such as “Sort the band like my existing tracks and leave the reference alone.”
See the [live checks](testing/project-organizer.md) for a worked test with 101 targets.
Read `find_tracks` with `layout: true` and raise `limit` until the unique IDs match `total`.
Each track includes its direct `parent_id` (null at the root), one-based sibling `position`,
live packed ARGB `color` and `active` where available. Unknown color or activation is null.
Add `palette: true` for `saved_palette` from the last saved CPR. Unsaved, unavailable or
ambiguous palettes return null. Check live examples before relying on saved color names.

Preview `update_track` with the returned `project_id` and a `layout` array of 1–64 edits,
for example `[{"id":"trk_…","parent_id":"trk_…","position":1,"name":"Lead","color":4292208716}]`.
Use actual IDs and the project's own colors. Apply by repeating the arguments with the
returned `revision`. Check `verified` and the individual steps. An empty plan needs no write.
Ordinary folders keep the signal path separate. Group-channel folders and unknown folder
routing are excluded from moves. Re-read after each batch. Use a named change set for
recovery. Each verified batch also returns `restore_layout` for immediate reversal.
If a revision expires, preserve intervening edits and preview only the remaining safe fields.

**Select and navigate.** Pass track IDs in `tracks` to [`set_selection`](tools.md#set_selection).
Direct track selection works with repeated names. Part and event selection and named colors
use the [managed preset](install.md#selection-preset) and require unique names. Check the
returned IDs. A named track color reports live `track_colors` and `color_verified` when they
match the unambiguous saved palette entry. For `cycle_notes`, focus the MIDI editor.
Both selection and [`project_view`](tools.md#project_view) use [Cubase command access](permissions.md).

**Disable a track without muting it.** For an explicit request, use `project_view` with
`action: "toggle_disabled"`, `active: false`, the current `project_id` and IDs in `tracks`.
Use `check_only: true` first to inspect targets. Only tracks in the opposite state change.
Selection is restored. State detection currently has native evidence on Windows x64.
Skip tracks whose state is unavailable. The bare command toggles the selection on every call.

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

## Audio cleanup

Ask [cubase-audio-cleanup](../.agents/skills/cubase-audio-cleanup/SKILL.md) to reduce room noise
between lines, leave breaths and soft attacks intact and level a loud line without moving a fader.
Use `update_events` for one specified fade.

1. For a dry comparison, use an empty audio track with matching format routed straight to an
   output. Read `get_audio_takes` with that track first and the source second. Pass the same
   IDs, project, revision and one half-open segment in project frames to `read_event_audio`.
   It prints a temporary unmuted event copy and undoes it. This uses undo history and can
   replace a redo branch. The print omits the original channel and its sends. The print track
   and output must be centered at unity, without inserts, active sends or automation.
   Check EQ, pan law, Auto Fades and channel configuration separately.
2. Use `mode: clip` for detection without event gain or fades, `mode: event` for event playback.
   The reported rate and channels describe the printed WAV. Offset is in project-rate frames
   at the first returned sample. This path does not inspect the original file's sample rate or
   infer available handles beyond the visible event. An unsupported event transform blocks use.
   The inventory revision guards edit metadata. The render revision identifies the print.
3. For editing, read a **new** inventory of just the linked source tracks. Give
   `edit_audio_regions` one unmuted, isolated event ID per track in `sources`. All windows
   must fit every source. A region such as `{"start":131520,"end":165120,"gain_db":-18}`
   attenuates relative to each event's current level. Untouched portions retain their original
   levels. Regions can also mute, cut or set individual fades. Optional `trim_start` and
   `trim_end` restrict the retained interval. Conflicting existing fades stop the operation.
4. Preview the full map with `apply` omitted. Each cut can use a centered native overlap
   with `crossfade_samples` and `curve: cubase_default`. This uses Cubase's current preset.
   No preference is changed. The readback verifies fade lengths. Verify the shape by rendering.
   Independent fades and mutes use zero overlap. Reserve the entire overlap in the selected range.
5. Apply once with the same revision and `apply: true`. All linked replacements use one undo
   step, plus one for native crossfades. Read the verified result and use a named change set.
   Never resubmit the same attenuation on newly cut events. Pass previously treated ranges
   to the detector with `--done`. Compare the dry prints, original files and mix on both
   sides of every join. See [measurements and remaining checks](testing/audio-cleanup.md).

## Audio comping

Ask [cubase-comping](../.agents/skills/cubase-comping/SKILL.md) to assemble an editable performance
from recorded audio. Keep MIDI take combination and listening-only feedback separate.

1. Stop transport. Use `find_tracks` to resolve IDs. For native lanes pass one audio track in
   `get_audio_takes.tracks`. For separate tracks, duplicate the lead once with `duplicate_track`
   and `parts: false`, check its output and put the empty copy first followed by the sources.
2. Keep the returned track order, `project_id`, `revision` and sample rate. All positions are
   project samples and the end is exclusive. A lane is a track plus the native vertical value.
   The event ID selects a particular recording segment. The visible event bounds limit handles.
   Equal priorities have no reliable tie-break. A null active value calls for listening.
3. For an audition, give `preview_audio_take` those IDs and revision plus one `segments` entry
   with `event`, `start` and `end`. The limit is 30 seconds. The render passes through the first
   track. For a comparison without lead inserts, start with an empty clean track and include the
   source tracks. Check the output path since master processing can still color the result.
   Use the returned file revision with `preview_audio`.
4. Preview `apply_audio_comp` with contiguous segments and a `reason` for each choice. At 48 kHz,
   a centered 10 ms transition needs `crossfade_samples: 480` and 240 samples from each side
   beyond the cut. Protect the whole locked phrase, including the pickup. Repeat with
   `apply: true` only after checking the proposed map. Restoring an earlier map requires fresh
   IDs and revision after undoing edits.
5. Verify the created IDs, sample offsets and fade lengths. Render the joins and the full lead.
   Crossfade shapes follow Cubase's settings. Zero overlap gives hard cuts. Use a named change
   set for the whole operation, including any destination track.

Audition uses temporary undoable edits and can replace a pending redo branch.
When the native priority setter is unavailable, the tool can switch a complete
pass by muting the original events reversibly. Partial promotion then stops.
See [runtime requirements and live measurements](research/comping.md).

## What it can do

The catalog includes 110 public tools, including `sing_melody` when Omnivocal is installed.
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
