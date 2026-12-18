---
name: cubase-rebuild-reference
description: Rebuild a passage of a stereo recording or stems as separate, editable Cubase tracks (drums, bass, chords, lead, answers). Use when the musician wants the actual parts of a recording reconstructed, not a production technique borrowed (that is cubase-adapt-reference).
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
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

- **The source.** The musician supplies the recording or stems:
  - A local client reads the file itself.
  - Otherwise, the musician approves it in the companion and you hear it with `preview_audio(reference)`.
  - The original file is never changed.
- **The time map.** Mark the pickup, beats, bar lines and section boundaries in reference seconds. Note half-time
  and double-time readings as alternatives until the groove decides.
- **The project map.** Keep a reference-seconds to project-position map, for example `ref 12.40 s = 9.1.1.0`, plus
  the tempo.
  - In an empty project, set the tempo with `set_tempo` first.
  - Confirm the map on a distinctive two-bar passage: render that span of the reconstruction and compare its
    onsets with the reference.

## 2. Evidence

- Use isolated sources where they exist (stems), and `listen.py notes` on exposed notes.
- Optional local beat, pitch or separation helpers count only if the musician installed them (see
  `cubase-listening`).
- Treat these as hypotheses until you hear them confirmed:
  - bleed between stems;
  - octave errors;
  - hidden inner voices;
  - ambiguous chords.
- `analyze_harmony` reads MIDI in the project. It does not transcribe the stereo recording; use it only on what
  you have already written.

## 3. Build in order

1. **Drums**, then **bass**: the time map lives or dies here.
2. **Chord rhythm**: write chord events (`write_chords`) where the track supports them, and the comping as notes.
3. **Lead**, then **answers**.
4. **Articulations** and **transitions**.

How to build:

- Use `add_track` and `write_notes` with explicit MIDI numbers (60 = C3 in Cubase's naming), one native part per
  role.
- Every part stays editable.
- Unrelated project content stays untouched.
- Never put the reference audio itself into the mix as the "reconstruction".

## 4. Sounds and comparison

- Audition candidate sounds on the phrase: `audition_sounds`, then `load_preset` or `set_instrument`.
- Render the reconstruction with the **same musical lead-in** as the reference excerpt.
- Align the two excerpts by the confirmed map before comparing them.
- Check isolated layers where that helps: `export_mix` with `tracks`.
- Name the most audible discrepancy, fix it, and repeat within a stated render budget (for example 8 renders).

## 5. Report

- The reconstructed parts and their tracks.
- Matched pitches and timing against what you heard.
- Instrument entries.
- What is **inferred** or **freely supplied** (for example an inner voice you could not hear).
- Check that the parts play with the reference muted or absent.
- `list_changes` holds the recovery.

## Evaluation (issue #80)

Case `rebuild-melody`, fixture `melody`: the written notes are scored against the key. Expect F1 ≥ 0.8 with a 50 ms
onset tolerance, and the pickup must be in place. A withheld stereo bounce with one tempo change is the live case.
