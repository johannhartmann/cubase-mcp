---
name: cubase-loop-to-song
description: Grow a looping 4- or 8-bar idea into a song form (intro, verse, pre-chorus, chorus, bridge, outro) with contrast and an energy curve, laid out on Cubase's arranger track and checked by ear at every section change. Use when the musician is stuck on a loop and wants it turned into a full arrangement or a form to try. Not for one entrance that should land harder (use cubase-arrange-by-ear), the transitions alone (use cubase-transitions) or a song from a brief (use cubase-song-session).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# From a loop to a song

**Trigger example:** "I have an eight-bar loop I like but I can't get past it. Make it into a song structure I can
work from."

Follow `cubase-listening`. A form is judged at its joins: what changes when a section starts, and whether the
listener notices. If no audio block reached you, say so and name the joins that remain unheard.

## 0. Scope

- Read `cubase_status` (edition, `cubase.limits`). Arranger track and chains work in Pro, Artist and Elements.
- Ask for the target: length (for example about three minutes), genre or reference, and what must stay (the loop's
  parts, the tempo). Without an answer the loop's notes stay exactly as they are and new material goes onto copies.
- Open a change set (`begin_changes`) before the first edit and close it (`end_changes`) after the last.

## 1. Read the loop

- Use `find_tracks` for the loop’s layers and `find_events` across the loop boundaries. Mark pickups and
  parts that extend past the loop so a copy does not double their attacks. For an explicit organization
  request, move only the new layers together with `update_track` (`tracks` and `folder`). Verify membership
  with `find_tracks` before selecting the folder with `set_selection` and checking `project_view` for folding.

- Read `get_markers` and `get_arranger` for existing sections. Use `project_overview` for a full inventory only when needed.
- Per track, the role: drums, bass, chords, lead, texture (`get_notes`; `analyze_harmony` for the chords and key;
  `analyze_timing` for the groove).
- Render the loop once (`export_mix` over its range) and listen: what carries it (a riff, the groove, a chord
  colour)? That element is the song's identity and must stay recognizable in every section.

## 2. Plan the form

Write a plan before any edit: per section its name, length in bars, which tracks play, what is new and its energy
from 1 to 5. Rules of thumb, adjusted to the genre:

- **Contrast by subtraction first:** a verse can be the loop with the chords thinned and the lead out; a chorus adds
  the full drums, the bass in a higher octave or a new top line.
- **One new thing per section:** a section change that changes nothing sounds like a loop restart.
- **Energy curve:** the second chorus bigger than the first, a bridge or breakdown lower than both, the last chorus
  the peak. Plan the curve, then fit the sections to it.
- **Harmony:** a verse can stay on the loop's chords; a pre-chorus or bridge needs a different harmonic area or
  rhythm (`cubase-reharmonize` for alternatives).
- **Lengths:** sections of 4, 8 or 16 bars; a two-bar extension before a chorus builds tension.

## 3. Lay it out

- Mark the sections: `write_markers` with `add` (`pos` and `end`: cycle markers), then `write_arranger` with
  `from_markers` so the arranger track has the same sections.
- Build the linear arrangement from copies, never by moving the original loop: `edit_arrangement` `copy` or
  `duplicate` per part into each section; `edit_time` `insert` to make room. Mute or thin a part for a section by
  editing its copy (`create_variations` kind `sparse` on that copy, or `edit_notes` `delete`).
- For a quick comparison of orders without moving parts, use arranger chains instead: `write_arranger_chain` with
  `entries` (section and `repeats`), one chain per candidate form, `activate` to play one. Render a chain with
  `export_mix` and `arranger_chain`.
- Check the plan's bar count against the result (`project_overview`, `get_markers`).

## 4. Listen at the joins

- Render every section change, two bars before to two bars after (`export_mix` with `from` / `to`), and the whole
  form once at low resolution.
- For each join say, with times in the clip: what changes (drums, bass register, density, a new line), whether the
  change is audible, and whether the energy goes the way the plan says. Use `analyze_audio` on the whole render for
  the loudness and density curve, and compare it with the planned energy.
- A join where nothing audible changes, or the energy drops where the plan rises, gets a revision: a fill or break
  (`cubase-transitions`), a held chord, a part entering late.
- If the musician gave a reference, `compare_structure` aligns the forms and shows what the reference does at each
  boundary; treat its `proposal` as ideas, never apply it blindly.

## 5. Hand over

- Report the form as a table (section, bars, what plays, what is new, energy) and what remains open (lyrics, a new
  top line, a bridge idea).
- Record the musician's opinion apart from yours. Keep or drop chains as they choose.
- Recovery: `list_changes` and `revert_changes` take the whole layout back; the loop itself was never edited.
