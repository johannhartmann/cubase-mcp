---
name: cubase-rebuild-reference
description: Rebuild a passage of a stereo recording or stems as separate, editable Cubase tracks (drums, bass, chords, lead, answers). Use when the musician wants the actual parts of a recording reconstructed. Not for borrowing a reference's production idea (use cubase-adapt-reference) or turning a hummed idea into notes (use cubase-phrase-to-part).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Rebuild a reference as editable parts

**Trigger example:** "Rebuild the eight bars around the hook from my stereo demo as separate editable tracks in
Cubase."

Follow `cubase-listening` for listening, evidence and records. If no audio reaches you, say so: a reconstruction
from measurements only is a guess, and must be called one.

## Faithful rebuild or borrowed technique?

Ask, or infer it from the words:

- "rebuild", "transcribe", "the same parts": this skill.
- "make mine sound like", "open up like": `cubase-adapt-reference`.

## 1. Source and anchors

- **Scope first.** Call `begin_changes` with the musician's words, and touch only the bars and tracks they named.
- **The source.** The musician supplies the recording or stems:
  - A local client reads the file itself.
  - Otherwise, the musician approves it in the MCP for Cubase editor and you hear it with `preview_audio(reference)`.
  - To work with it in project time, `import_audio` places it on a track of its own. The file stays where it is and
    is only read; keep that track out of every render of the reconstruction (`export_mix` with `tracks`), and
    remove or mute it at the end if the musician wants it gone.
  - The original file is never changed.
- **The time map.** Mark the pickup, beats, bar lines and section boundaries in reference seconds.
  - Onsets: `export_mix` of the reference track alone, then `preview_audio` (its `onsets_s`, also of short
    hits), and `listen.py notes` on exposed passages.
  - `compare_structure` with `reference` suggests a tempo and sections, each with a confidence. A low confidence
    is no tempo: derive it from the intervals between strong onsets (snare, kick).
  - Look for a **tempo change**: the onset intervals change, or the beat grid stops fitting. Note where it starts
    and whether it jumps or ramps.
  - Note half-time and double-time readings as alternatives until the groove decides (snare on 2 and 4, or on 3?).
- **The project map.** Keep a reference-seconds to project-position map, for example `ref 12.40 s = 9.1.1.0`, plus
  the tempo.
  - In an empty project, set the tempo first: `set_tempo` for the opening tempo, again with `at` for each change.
  - Put the reference start at a bar line, so that the pickup falls in a lead-in bar.
  - `map_project_time` turns the onset seconds into positions (`origin` = where the reference starts). Onsets that
    land a few ticks after the beat confirm the map; a drift across bars means the tempo is wrong.
  - Mark the anchors with `write_markers`: the pickup, the sections, and each tempo change.
  - Confirm the map on a distinctive two-bar passage, best one that crosses a tempo change: render that span of
    the reconstruction and compare its onsets with the reference's.

## 2. Evidence

- Verify each pitch you describe as exact against the same passage. For MCP-only work, inspect
  `preview_audio` with `kind: "spectrogram"` on the pinned render. If overlapping partials prevent a
  reliable octave or chord reading, label that voicing as a proposed reconstruction.
- Use isolated sources where they exist (stems), and `listen.py notes` on exposed notes. On a full mix it merges
  most notes into a few long events: use short windows (`--from`/`--to`) around one exposed note.
- Without stems, measure the mix per beat or eighth, at the times the map gives: the strongest low partials give
  the bass, the partials above the chords give the lead, energy at the kick and snare times gives the drums. Say
  which parts you could not separate (often hi-hats and inner voices).
- Optional local beat, pitch or separation helpers count only if the musician installed them (see
  `cubase-listening`).
- Treat these as hypotheses until you hear them confirmed:
  - bleed between stems;
  - octave errors: pitch methods err by octaves, and a sound may play an octave or two away from its written
    note;
  - hidden inner voices;
  - ambiguous chords.
- `analyze_harmony` reads MIDI in the project. It does not transcribe the stereo recording; use it only on what
  you have already written (it shows, for example, which bass note makes an inversion).

## 3. Build in order

Keep imported sources and new parts separate. Before adding another layer, use `find_tracks` and
`find_events` to check for an existing entry at the anchor. For a requested folder move, batch
`update_track` with `tracks` containing only new parts’ track IDs. Recheck the originals after the move.

1. **Drums**, then **bass**: the time map lives or dies here.
2. **Chord rhythm**: write chord events (`write_chords`) where the track supports them, and the comping as notes.
   `write_chords` creates the chord track when there is none: say so, it is a project change too.
3. **Lead**, then **answers**.
4. **Articulations** and **transitions**.

How to build:

- Use `add_track` and `write_notes` with explicit MIDI numbers (60 = C3 in Cubase's naming, which `listen.py`
  follows too), one native part per role.
- Every part stays editable.
- Unrelated project content stays untouched.
- Never put the reference audio itself into the mix as the "reconstruction".

## 4. Sounds and comparison

- Audition candidate sounds on the phrase: `audition_sounds`, then `load_preset` or `set_instrument`.
  - Start the phrase range before its first note (a bar earlier): a note that starts exactly at `from` can be
    missing from the preview renders.
  - Drum kits and samplers load in the background: a render right after loading can be silent. Check the level
    before you judge it.
  - Choose by the same notes in the reference: the pattern of partials, not only the level. Then re-measure the
    pitch the chosen sound actually plays; a preset can sound an octave or two away from the written note. Move
    the written notes until the sounding pitch matches.
- Render the reconstruction with the **same musical lead-in** as the reference excerpt: the same start bar and
  length, `export_mix` with `tracks` set to the rebuilt tracks only.
- Align the two excerpts by the confirmed map before comparing them. `compare_reference` and `listen.py ab`
  average over the excerpt and do not align in time: compare beat by beat at the mapped times as well.
- Check isolated layers where that helps: `export_mix` with `tracks`, to tell which layer causes a difference.
- Synth renders vary from one render to the next. A difference smaller than that variation is noise
  (`measure_render_variation`).
- Name the most audible discrepancy, fix it, and repeat within a stated render budget (for example 8 renders).
  When the budget is spent, report what is still different.

## 5. Report

- The reconstructed parts and their tracks, the tempo map and the anchors.
- Matched pitches and timing against what you heard or measured.
- Instrument entries (which part starts where, the pickup included).
- What is **inferred** or **freely supplied** (for example an inner voice or a hi-hat pattern you could not hear,
  a sound chosen on weak evidence), apart from what was measured.
- If only measurements were available, say so and name what remains unheard.
- Check that the parts play with the reference muted or absent: render only the rebuilt tracks, and read them
  back with `get_notes`.
- `list_changes` holds the recovery: `end_changes` closes the set.
