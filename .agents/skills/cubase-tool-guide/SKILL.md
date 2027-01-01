---
name: cubase-tool-guide
description: Start here when using MCP for Cubase. Says which of its tools fits a task (read, write notes, arrange, sounds, mix, automation, recording, listening, comparing, delivery), how changes are grouped, checked and taken back, what to do when a call fails, and which Cubase skill takes over. Use before the first tool call of a task and whenever it is unclear which tool to use. Not a workflow of its own; it hands over to the other cubase-* skills.
compatibility: Requires Cubase running and MCP for Cubase connected to the agent. Judging sound follows the cubase-listening skill.
---

# Using MCP for Cubase

MCP for Cubase edits the project that is open in Cubase, live, while the musician works in it too. This skill is the map:
the first calls, the rules every change follows, the tool for each kind of task, and the skill to hand over to.
The tool descriptions have the parameters; read the one you call.

## 1. First calls

1. `project_summary` for an overview of a large project (sections, tracks with content, selection, locators, the
   section the musician is in); `project_overview` when the project is small or you need every track's parts and ids.
2. When the musician says "this", "here", "these notes": `get_selection`, and pass the ids it returns.
3. Positions you will need: `get_markers` (sections, cycle markers), `locators`, `get_arranger`.
4. Before a plan that adds tracks, insert effects or sends, or uses Expression Maps: `cubase_status` for the
   Cubase edition and `cubase.limits` (what the edition lacks, how many tracks, slots and sends it allows).
5. Every result carries `since_your_last_call`: what the musician or another client did in between. Re-read what it
   names before you change it again.
6. If a call reports that Cubase or the project is not reachable: `cubase_status`, then tell the musician what it
   says (Cubase not running, no project open, the extension not switched on). Do not retry in a loop.

## 2. Rules for every change

- **One request, one change set.** For anything with more than one edit: `begin_changes` with the musician's words,
  the edits, `end_changes`. `list_changes` says what a set did; `revert_changes` takes it back.
- **Read before you write.** Read what you are about to change (`get_notes`, `get_mixer`, `get_inserts`,
  `get_channel_strip`, `get_automation`, `get_sends`) so you can describe the change and check it afterwards.
- **Preview first where a tool offers it.** `dry_run`, a call without `confirm`, `apply_mix_setup` without `apply`,
  `export_delivery` without `confirm`, `revert_changes` without `confirm`: show the plan, then run it.
- **Recovery.** Every change result has `recovery`:

  | kind | What it means | How to take it back |
  | --- | --- | --- |
  | `undo` | steps in Cubase's undo history | `undo` with `steps` = `undo_steps` (with `before_undo` / `after_undo` calls), or `revert_changes` |
  | `restore` | mixer, effects, sends, EQ: not in the undo history | run the calls in `restore` |
  | `lost` | settings that cannot be rebuilt | only with the musician's agreement beforehand |
  | `unknown` | e.g. `run_command` | do not assume it can be undone |

  Keep change set ids and restore calls in your answer, so the musician can take a change back later.
- **Nothing is thrown away silently.** Replacing a plug-in or instrument needs `discard: true`; ask first when the
  old settings would be `lost`.
- **Never save on your own.** `save_project` only when the musician asks or agrees: a save cannot be undone. A
  `save_project` with `copy: true` is a safe way back before a big change, and leaves the project file alone.
- **Access modes are the musician's decision.** A refusal that names the access mode (Read only, Edit together,
  Full access): tell the musician; do not work around it with other tools.
- **Audible changes are checked by ear.** After a change that should sound different, render the passage and judge it
  as `cubase-listening` says, against the version before. A setter's success is not proof that it sounds different.

### From a search to a safe edit

- Preserve the musician’s selection. Use `find_tracks` to narrow by name, type, direct parent folder or output.
  Pass the matching IDs to `find_events` with a cycle marker or a time range. Parts overlap the range.
  Notes start inside it, including the start and excluding the end. Include the lead-in to catch held notes.
  Compare `total` with the rows returned. Narrow the search or raise the limit before using a partial list.
  Resolve ambiguous roles with the musician. Use IDs from the active project and refresh after edits.
- Only change the view when requested. `set_selection` takes track IDs or uniquely named part/event IDs
  in `parts`. Part selection and named colors require unique names and the installed Project Logical Editor preset. Verify IDs
  before `project_view`. Both use command permission. Test the action with `check_only: true` first.
  For an explicit activation state, read `find_tracks` with `layout: true`, then use `project_view` with
  `action: "toggle_disabled"`, `active: true` or `active: false`, the project ID in `project_id: "prj_…"` and exact IDs in `tracks`. Skip unavailable states.
  A bare toggle checks selection eligibility only. Never repeat it blindly.
- Use `tracks` instead of `track` for the same `update_track`, `set_mixer`, `set_send`, `set_channel_eq` or
  `set_insert` operation on 1–64 distinct targets. Inspect each target first. Match insert identity and slot,
  send destination and EQ band as applicable. Separate exceptions and exclude protected tracks.
  For the same **offset**, pass e.g. `volume_delta_db: -2` to `adjust_levels`. Exclude silent faders, automation-controlled
  volume and out-of-range results. For a common **absolute level**, use `set_mixer` with e.g. `volume_db: -12`.
  Whole-channel changes affect every section. Avoid applying the same gain to a bus and its members.
- A batch can stop after some tracks changed. Check `completed`, per-track recovery and actual state, close
  the change set and review a revert plan before retrying only the unresolved targets. Never reapply the whole offset.
- Preview `manage_inserts` with the exact source and destination and omit `apply`. Compare both slots
  again before committing. Transfer only writable exposed parameters and bypass. Private plug-in state,
  automation and side-chain routing do not travel. Get approval for loss before moving, swapping or
  overwriting with `discard: true`. Verify parameters and listen after applying.

## 3. Which tool for which task

### Read the project

| Task | Tool |
| --- | --- |
| The project at a glance | `project_summary`, `project_overview` |
| What is selected | `get_selection` |
| Search by track, folder or output and find parts or notes in a passage | `find_tracks`, `find_events` |
| Select tracks or parts by ID and verify the result | `set_selection`. For individual notes pass IDs to `edit_notes` instead. |
| Zoom, fold folders, move or disable selected tracks | `project_view`. Check availability first. Toggle only audio, MIDI or instrument tracks in the same state and verify before repeating. |
| Notes, controllers, articulations | `get_notes`, `get_controllers`, `get_articulations`, `get_expression_maps` |
| Chords and keys on the chord track | `get_chords_and_keys` |
| Chords and key from the notes themselves | `analyze_harmony` |
| How tight or even a part is played | `analyze_timing` |
| Sections, markers, arranger | `get_markers`, `get_arranger` |
| Many times from a recording to bars and beats | `map_project_time` |

### Write and edit MIDI

| Task | Tool |
| --- | --- |
| A new empty part | `create_part` |
| New notes | `write_notes` |
| Change, move or delete notes | `edit_notes` |
| Controllers (CC 1, CC 11, pitch bend) | `write_controllers` |
| Articulations, expression maps | `set_articulations`, `set_expression_map`, `delete_expression_map` |
| Tighten timing | `quantize_notes` (MIDI), `quantize_audio` (audio, sliced at attacks) |
| Loosen timing and velocity | `humanize_notes` |
| Take another part's groove | `transfer_groove` |
| Several versions of a part to choose from | `create_variations` (proposals first, nothing changes until kept) |
| Chords onto the chord track; tracks that follow it | `write_chords`, `follow_chord_track` |
| A sung demo of a melody | `sing_melody` (see `cubase-vocal-direction`) |

### Arrange and time

| Task | Tool |
| --- | --- |
| Insert, delete or clear time across **all** tracks | `edit_time` |
| Move, copy, split, duplicate or delete **parts and events** | `edit_arrangement` |
| Trim, mute, fade, rename, transpose, stretch **one** part or event | `update_events` |
| Sections and play orders on the arranger track | `write_arranger`, `write_arranger_chain` |
| Markers and cycle markers | `write_markers` |
| Tempo and time signature | `set_tempo`, `set_time_signature` |

### Tracks, sounds and effects

| Task | Tool |
| --- | --- |
| Add, duplicate, rename, move, delete a track; Track Versions | `add_track`, `duplicate_track`, `update_track` |
| Which plug-ins exist | `list_plugins` |
| Find presets | `list_presets` |
| Hear a phrase with other instrument presets | `audition_sounds` |
| Rank presets by how close they sound to a reference | `find_similar_sounds` |
| Load the instrument of a track | `set_instrument` |
| Load a sound or effect preset | `load_preset` |
| Compare, copy, move or swap insert settings | `manage_inserts`. Preview first. Only exposed writable parameters and bypass transfer. |
| Put an effect in an insert slot | `get_inserts`, `set_insert` |
| Effect parameters | `get_plugin_params`, `set_plugin_params` |
| Keep a sound while the musician tweaks a plug-in by hand, then compare | `watch_sound` |

### Mix

| Task | Tool |
| --- | --- |
| Trace a silent channel through main outputs | `trace_signal`. Check the sends separately and render to verify sound. |
| Change several faders by the same number of dB | `adjust_levels`. Read completed steps before retrying a partial batch. |
| Volume, pan, mute, solo, output | `get_mixer`, `set_mixer` |
| A level to a **measured** target (e.g. bass 2 LU down in the chorus) | `tune_to_target` |
| Channel EQ; gate, compressor, limiter | `get_channel_strip`, `set_channel_eq`, `set_channel_strip` |
| Sends and side-chains | `get_sends`, `set_send`, `set_sidechain` |
| Places in the mix worth listening to | `review_mix` |
| Which tracks overlap in which bands | `compare_tracks` |
| One change on a passage, measured and reversible | `try_mix_experiment` |
| Copy a channel setup to other tracks or projects | `capture_mix_setup`, then `apply_mix_setup` |

### Automation

| Task | Tool |
| --- | --- |
| What can be automated | `list_automation_targets` |
| Read or write points | `get_automation`, `write_automation` |
| A delay throw, a reverb swell, a filter rise | `automation_gesture` |

### Recording

| Task | Tool |
| --- | --- |
| What a recording would capture now | `get_recording_setup` |
| Arm tracks, inputs, monitoring, click, count-in | `set_recording_setup` (it does not start recording) |
| Start, stop, locate | `transport` (`locate`, then `record`) |
| Compare and combine recorded audio takes | `get_audio_takes`, `preview_audio_take`, `apply_audio_comp` with `cubase-comping` |
| Reduce gaps and even out linked audio events | `read_event_audio`, `edit_audio_regions` with `cubase-audio-cleanup`. A single fade uses `update_events`. |
| Notice a new take and review it | `review_passage` (opt-in), `wait_for_event`; then `cubase-take-coach` |

### Listen and measure

| Task | Tool |
| --- | --- |
| Render a passage (or stems) to listen to | `export_mix` |
| Several views of one passage, aligned (full mix, track alone, mix without a track) | `render_contexts` |
| An excerpt, waveform or spectrogram of a render for the conversation | `preview_audio` |
| Loudness, peaks, bands, width, a timeline per bar | `analyze_audio` |
| Variation of unchanged renders and musical consistency of isolated Omnivocal takes | `measure_render_variation` |
| A blind, level-matched choice by the musician | `audition_takes` |

### Compare with a reference

| Task | Tool |
| --- | --- |
| Loudness, tonal balance, dynamics, width against a reference | `compare_reference` |
| Song form and transitions against a reference | `compare_structure` |

### Delivery and files

| Task | Tool |
| --- | --- |
| Named versions (full mix, instrumental, stems) of one range, written and checked | `export_delivery` |
| Check delivery files, exact float32 stem sums (mix and stem roles) and codec previews (AAC, MP3, Opus) | `check_delivery` |
| Import audio or MIDI | `import_audio`, `import_midi` |
| Export MIDI | `export_midi` |
| Save, or a copy as a way back | `save_project` (only when asked) |

### Transport, the musician and the rest

| Task | Tool |
| --- | --- |
| Locators, play position, play and stop | `locators`, `transport` |
| Wait for the musician to do something in Cubase first | `wait_for_event` |
| What happened that you did not do | `get_events` (also `since_your_last_call` in every result) |
| A Cubase function no tool covers | `list_commands`, then `run_command` (last resort: acts on the focused window and selection, recovery unknown) |
| Connection and problems | `cubase_status`, `diagnostics` |

The `debug_*` tools and `raw_request` are for developing MCP for Cubase, not for musical work.

## 4. Tools that are easy to mix up

- **`undo` or `revert_changes`?** `undo` takes back the last steps in Cubase's history, whoever made them.
  `revert_changes` takes back one change set, also later, and shows a plan when it has to work selectively. For your
  own grouped changes, use `revert_changes`.
- **`set_mixer` or `tune_to_target`?** `set_mixer` sets a value. `tune_to_target` renders and measures until a
  loudness or band target is met; use it when the goal is a measured result.
- **`export_mix`, `render_contexts` or `export_delivery`?** `export_mix` renders one file to listen to (render cache).
  `render_contexts` renders several aligned views of one passage for comparison. `export_delivery` writes files meant
  to leave the studio.
- **`analyze_audio`, `review_mix` or `compare_tracks`?** `analyze_audio` measures one render. `review_mix` points to
  places worth listening to. `compare_tracks` shows where tracks share bands. None of them replaces listening.
- **`list_presets`, `audition_sounds` or `find_similar_sounds`?** Search, hear in place, rank by sound.
- **`set_instrument`, `load_preset` or `set_insert`?** The instrument of a track, a sound or effect preset, an effect
  in a slot.
- **`write_automation`, `automation_gesture` or `try_mix_experiment`?** Points you specify, a musical gesture shaped
  for you, a measured trial on a passage that stays live until it is reverted.
- **`edit_time`, `edit_arrangement` or `update_events`?** All tracks over a range, whole parts and events, the
  properties of one part or event.
- **Audio events or `get_events`?** Locate parts and audio events with `find_events` and inspect details in
  `project_overview`; change them with `update_events` or `edit_arrangement`. `get_events` is something else: the log
  of what the musician or another client did in Cubase.
- **`check_delivery` or `analyze_audio`?** Files that exist, for delivery; a render of the project, for judging.

## 5. Hand over to a skill

| The musician wants | Skill |
| --- | --- |
| Organize a project by family, folder, order, name and color | `cubase-organize-project` |
| Anything judged by sound | `cubase-listening` (always, together with the skills below) |
| Direct a production through several stages | `cubase-creative-director` |
| Identify why one passage sounds generic | `cubase-anti-triviality` |
| Critique a production with listening evidence | `cubase-production-critic` |
| Compare melodic variants under fixed constraints | `cubase-melodic-intelligence` |
| Compare matched sections of a reference and the mix | `cubase-reference-intelligence` |
| A song from a brief, several versions to choose from | `cubase-song-session`, `cubase-song-audition` |
| A melody over chords; words on a melody | `cubase-topline`, `cubase-lyrics-to-melody` |
| A sung demo | `cubase-vocal-direction` |
| Backing vocals, doubles | `cubase-vocal-arrangement` |
| Bass and drums for a progression | `cubase-rhythm-section` |
| A second line, answers | `cubase-counterline` |
| Other chords, a key change | `cubase-reharmonize` |
| A motif that evolves | `cubase-motif-development` |
| A loop grown into a song | `cubase-loop-to-song` |
| A chorus that should land harder | `cubase-arrange-by-ear`, `cubase-transitions` |
| A hook that gets lost | `cubase-hook-clarity` |
| A sketch for orchestra | `cubase-orchestrate` |
| Parts that sound programmed | `cubase-performance-realism` |
| A hummed or played idea as MIDI | `cubase-phrase-to-part` |
| A sound for a role; a synth moved toward a reference | `cubase-preset-by-role`, `cubase-synth-match` |
| A mix problem heard in a passage | `cubase-mix-by-ear` |
| A reference's idea in this song; a passage rebuilt as parts | `cubase-adapt-reference`, `cubase-rebuild-reference` |
| Build an editable audio comp from lanes or separate takes | `cubase-comping` |
| Clean recorded vocals or linked microphones | `cubase-audio-cleanup` |
| Feedback on a recorded take | `cubase-take-coach` |
| Music to picture cues | `cubase-score-to-picture` |
| Export, release files, a check before upload | `cubase-delivery` |

For a task no skill covers (preparing a recording, editing audio), use the tables above and the rules in
section 2.

## 6. When a call fails

1. Stop. Do not repeat the same call, and do not try another tool to force the same result.
2. Read the error: it names what was wrong (an unknown track, a position outside the project, a refused discard, the
   access mode) and often what to do.
3. If part of a change may have happened: `list_changes` (and `get_events`), then read the objects concerned.
4. Fix the cause and try once more, or tell the musician what is in the way.
5. If Cubase does not answer: `cubase_status`; with the musician's agreement, `diagnostics` for a report.
