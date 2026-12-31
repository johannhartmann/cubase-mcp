---
name: cubase-arrange-by-ear
description: Make a section entrance (usually a chorus) land harder by changing the arrangement, not the level. Use when the musician says a chorus, drop or entrance does not stand out although it is loud enough, and wants arrangement ideas or edits checked by ear in Cubase. Not for a part that is masked or too quiet (use cubase-mix-by-ear), the fill or break leading in (use cubase-transitions) or a whole form from a loop (use cubase-loop-to-song).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Arrange by ear

**Trigger example:** "The chorus is already loud enough. Make its first line land harder while keeping the lead,
chords and master level unchanged."

Follow `cubase-listening` for how to listen and what counts as evidence. If no audio reaches you, say what remains
unheard and work from measurements only.

## 1. Resolve the scope

- Match the editable layers with `find_tracks` and run `find_events` across the transition, including pickups.
  Separate parts crossing the boundary from parts wholly inside it. If the musician wants to see the cut,
  pass the approved part IDs to `set_selection`, verify the result and check `project_view` with
  `action: "zoom_selection"` before zooming. Editing by ID needs no focus change.

- **The transition.** `project_summary` gives the sections and locators. Name the entrance, for example
  `Chorus 1 at 17.1.1.0`, and the first phrase after it.
- **Protected tracks.** These are what the musician said to keep, such as the lead, the chords and the master.
  Write the list down. Nothing on it is edited, and no master gain changes.
- **The edit scope.** A request for ideas only stops after step 3: propose, do not edit.
- **Take the "before" state now**, before anything changes: `get_notes` of each protected track,
  `get_chords_and_keys`, `get_mixer`, and a render of one passage the edit must not touch (another section).
  Step 6 compares against these.

## 2. Listen to the transition

- Render one excerpt from at least one bar before the entrance through the first phrase. Use `export_mix` with
  `from` and `to`, then `preview_audio` with `media: true`. Keep its `file` and `revision`: it is the original.
- Listen for:
  - **Pulse:** does the groove change at the entrance? A lead-in that is busier than the chorus makes the
    entrance feel like a drop in energy.
  - **Space:** is there a gap before the downbeat?
  - **Register:** which instruments sit with the lead?
  - **Competing lines:** what answers or fills over the hook?
- If there is a second chorus, render it the same way (same length of lead-in and phrase) and compare.
- Link every observation to a time in the clip. Check the likely source against project data:
  - `compare_tracks` over the transition, with the lead and the suspects: a conflict in the lead's band where both
    sound together most of the time names the competing part and the positions where it happens;
  - `get_notes` of the suspect track in that bar;
  - for the two choruses, `compare_structure` with the first render as `file` and the second as `reference`,
    each with its sections in seconds (`sections`, `reference_sections`; lead-in and chorus). Its `transitions`
    compare the attacks, low end and top end across each entrance. Its bars count from the start of each file,
    not the project.

## 3. Propose distinct edits

Offer at least two edits that change *different* things, and say what each should do. For example:

- A half-bar rest in the drums and bass before the downbeat. *Contrast: the entrance arrives after silence.*
- Move the guitar answer into a gap of the lead. *The hook is no longer masked in its first line.*
- Thin the pad's register under the lead for the first two bars.

- Give every layer one job (hard attack, held tone, low impulse, answer). When two parts do the same job, propose
  hearing one of them alone.
- For a transition effect: automate a filter or effect sweep (`write_automation`), render the passage
  (`export_mix` with `from` and `to`), and bring a characteristic slice back as audio (`import_audio`) where the
  musician wants it.

For an entrance that repeats (a second chorus, a last chorus), change it against the previous one:

| goal | change from the previous statement | check |
| --- | --- | --- |
| make the first sing-along easy | leave voice, pulse and answer alone | is the spoken rhythm clear without the chord pad? |
| open up the second chorus | move a short instrumental accent from the verse to a new place | can the source and the new place be found in the project? |
| speed up a build | try wide vocal entries every four bars, then every two, then every bar | does the density rise at the same tempo? Thin it out again if the width stays |
| make the finale bigger | put a counter-figure introduced on its own earlier into the chorus's gaps | can title and answer still be told apart? |
| isolate a punchline | let bass, riff or drums stop briefly before the target word | does the return mark a beat, or cover the next line? |

Change one part at a time while judging an effect; a change of every track at once hides which one worked.

An edit that touches several tracks (drums *and* bass) is one candidate per part in step 4; say so.
If the lead-in is already sparse and the entrance already contrasts (the attacks, low end or level rise at the
downbeat, nothing competes in the lead's band), say that, and make "keep the original" the first proposal.

## 4. Build the candidates (only when edits are requested)

Open a change set with `begin_changes` in the musician's words, and `end_changes` when done.

- **One part:**
  - Read the part with `get_notes` right before proposing. Use `create_variations` with `kind: "notes"` on that
    part: the candidate is the *whole* part as it should be afterwards (starts in beats from the part start),
    so build it from the notes you just read. Keep `kind: "original"` in the list.
  - A candidate whose id equals the original's changes nothing: drop it.
  - Hear each candidate: call again with the **same** `variations`, plus `preview` (ids), the proposal's
    `revision`, `listen: "mix"` and `preview_from` / `preview_to` over the same range as the original render.
    The previews are written, rendered and undone; nothing stays.
  - A stale part revision is refused (preview and apply alike). Re-read the part, rebuild the candidate from the
    current notes, so edits made since are kept, and propose again. Never apply against a part that changed.
- **A structural alternative**, for example a bar removed or repeated:
  - It needs arranger sections: `get_arranger`, and `write_arranger` (`add`, or `from_markers`) if there are
    none.
  - Write a new chain with `write_arranger_chain` (`chain`, `entries`), without `activate`. The active chain,
    the sections and the timeline stay as they are.
  - Render it with `export_mix(arranger_chain)`. Its `timeline` says where each section lies in the file.
  - `preview_audio(file, segment)` plays one section of the chain. To hear the jump itself, use `offset_s` /
    `length_s` across the join (the answer lists the segments inside the excerpt).
  - Jumps are hard cuts: a reverb or delay tail ends at the jump. Say so when judging a transition built this way.

## 5. Compare fairly and decide

- Compare each candidate as **one continuous excerpt over the same range**, including the lead-in. Match the
  overall loudness: `audition_takes` with `level_match` (the original render and the preview files), or
  `listen.py ab`, which cuts both files at the same seconds. For a chain, render the original with `export_mix`
  over the same sections in their original order, so the lead-in and the entrance fall at the same seconds.
- Keep the verse-to-chorus level relationship: measure the lead-in and the first chorus bars of each candidate
  separately (`analyze_audio` timeline) and compare the step with the original's. A candidate that only wins by
  being louder, or that makes the chorus quieter than its lead-in, does not win.
- The original is always a candidate. If no edit helps, recommend the original.
- Apply only the variant the musician chose: `create_variations` with the same `variations`, `apply` and its
  revision; or, for a chain, `write_arranger_chain` with `activate: true` (and `arranger_mode` on, so playback
  follows it).

## 6. Check what did not change

Compare against the "before" state of step 1:

- the lead notes (`get_notes`);
- harmonic events (`get_chords_and_keys`);
- the master and track volumes (`get_mixer`; a new arranger or chord track only adds a name to the tracks
  without an audio channel);
- unrelated passages: render the same passage again and compare it with `analyze_audio` (`compare_to`). Many
  instruments never render twice the same, so `difference_db` is rarely zero: measure the normal spread with
  `measure_render_variation` and pass it as `baseline`.

Report any difference. `list_changes` / `revert_changes` hold the recovery: show the plan, then confirm it. Do not
undo the musician's own edits made in between.
