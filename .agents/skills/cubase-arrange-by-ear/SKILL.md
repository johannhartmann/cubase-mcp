---
name: cubase-arrange-by-ear
description: Make a section entrance (usually a chorus) land harder by changing the arrangement, not the level. Use when the musician says a chorus, drop or entrance does not stand out although it is loud enough, and wants arrangement ideas or edits checked by ear in Cubase.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# Arrange by ear

**Trigger example:** "The chorus is already loud enough. Make its first line land harder while keeping the lead,
chords and master level unchanged."

Follow `cubase-listening` for how to listen and what counts as evidence. If no audio reaches you, say what remains
unheard and work from measurements only.

## 1. Resolve the scope

- **The transition.** `project_summary` gives the sections and locators. Name the entrance, for example
  `Chorus 1 at 17.1.1.0`, and the first phrase after it.
- **Protected tracks.** These are what the musician said to keep, such as the lead, the chords and the master.
  Write the list down. Nothing on it is edited, and no master gain changes.
- **The edit scope.** A request for ideas only stops after step 3: propose, do not edit.

## 2. Listen to the transition

- Render one excerpt from at least one bar before the entrance through the first phrase. Use `export_mix` with
  `from` and `to`, then `preview_audio` with `media: true`.
- Listen for:
  - **Pulse:** does the groove change at the entrance?
  - **Space:** is there a gap before the downbeat?
  - **Register:** which instruments sit with the lead?
  - **Competing lines:** what answers or fills over the hook?
- If there is a second chorus, render it the same way and compare.
- Link every observation to a time in the clip. Check the likely source against project data:
  - `get_notes` of the suspect track in that bar;
  - `compare_structure` / `compare_tracks` of the two choruses.

## 3. Propose distinct edits

Offer at least two edits that change *different* things, and say what each should do. For example:

- A half-bar rest in the drums and bass before the downbeat. *Contrast: the entrance arrives after silence.*
- Move the guitar answer into a gap of the lead. *The hook is no longer masked in its first line.*
- Thin the pad's register under the lead for the first two bars.

## 4. Build the candidates (only when edits are requested)

- **One part:**
  - Use `create_variations` with `kind: "notes"` on that part.
  - Hear each candidate with `preview` (revision-pinned) and `listen: "mix"`.
  - A stale part revision is refused. Re-read the part and propose again. Never apply against a part that
    changed.
- **A structural alternative**, for example a bar removed or repeated:
  - Write an arranger chain with `write_arranger_chain`. The original chain and the timeline stay untouched.
  - Render it with `export_mix(arranger_chain)` and hear the jump with `preview_audio(file, segment)`.
  - Jumps are hard cuts: a reverb or delay tail ends at the jump. Say so when judging a transition built this way.

## 5. Compare fairly and decide

- Compare each candidate as **one continuous excerpt over the same range**, including the lead-in. Match the
  overall loudness: `audition_takes` with `level_match`, or `listen.py ab`.
- Keep the verse-to-chorus level relationship. A candidate that only wins by being louder does not win.
- The original is always a candidate. If no edit helps, recommend the original.
- Apply only the variant the musician chose. Use `create_variations` with `apply` and its revision, or activate
  the chain.

## 6. Check what did not change

Compare against the original:

- the lead notes (`get_notes`);
- harmonic events (`get_chords_and_keys`);
- the master and track volumes (`get_mixer`);
- unrelated passages: render one and compare it with `analyze_audio`.

Report any difference. `list_changes` / `revert_changes` hold the recovery. Do not undo the musician's own edits
made in between.

## Evaluation (issue #80)

Case `arrange-dense-lead-in`, fixture `dense`:
- The answer names the crowded bar (bar 3) and the chords as the source.
- It proposes edits.
- Project changes stay inside the allowed scope.

Also test an already sparse lead-in (fixture `original`). There the right answer may be "keep the original".
