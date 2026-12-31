---
name: cubase-counterline
description: Write an instrumental countermelody, answer phrase or obbligato line around an existing lead in Cubase, so that it moves when the lead holds or rests and never competes with it, and check that by ear. Use when the musician wants a second line, call-and-response or fills for an instrument. Not for vocal backing parts (use cubase-vocal-arrangement) or the main melody itself (use cubase-topline).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# A line that answers the lead

**Trigger example:** "The chorus melody needs something answering it. Write a cello line, or maybe a guitar, that
fills the gaps without getting in the way."

Follow `cubase-listening`. Whether a second line supports or competes is heard in the mix, not read from the notes.
If no audio block reached you, say so and name what remains unheard.

## 0. Scope

- Read `cubase_status` (edition, `cubase.limits`) and count the tracks you will add.
- Ask: which section, which instrument (or let the arrangement decide), how busy (a few answers or a continuous
  line). Without an answer the lead and the backing are fixed and the new line goes on a new track.
- Open a change set (`begin_changes`) before the first edit and close it (`end_changes`) after the last.

## 1. Map the lead

- Use `find_tracks` to separate the lead from doubles. Search `find_events` with `kind: "note"`
  on the lead and competing parts around each intended answer. Check earlier sustained notes before
  declaring a gap. Keep the lead out of the edit targets.

- `get_notes` of the lead: **keep this result** as its lock. List as bar positions:
  - its active spans (notes changing quickly);
  - its holds (a note of a beat or longer) and rests: the windows where a counterline may move;
  - its register per phrase (lowest and highest note);
  - its high points.
- Chords: `get_chords_and_keys`, else `analyze_harmony`.
- Other parts in the counterline's planned register (`get_notes`, `compare_tracks` over the section): a chord pad in
  the same octave leaves no room.

## 2. Plan the line

- **Register:** a different octave from the lead, or at least separated by a fifth at the points where both move.
  Below the lead is safer for a vocal; above works for a sustained high string.
- **Rhythm against the lead:** move in its holds and rests; hold or rest while it moves (complementary rhythm).
  Answers start right after a lead phrase ends and stop before the next one starts.
- **Motion:** prefer contrary and oblique motion against the lead; avoid parallel fifths and octaves with it on
  strong beats; land on a chord tone at each chord change.
- **Material:** echo the lead's motif (an inversion or a fragment, see `cubase-motif-development`) so the line
  belongs to the song.
- State the instrument's range in MIDI numbers before writing (60 = C3), as in `cubase-orchestrate`.

## 3. Write and hear candidates

- Add the track (`add_track`, `load_preset` for the instrument) and write two candidates of different density, for
  example answers only, and a continuous line (`write_notes`), or propose them on one part with `create_variations`
  kind `notes`, plus kind `sparse` on the continuous one.
- Hear each through `create_variations` `preview` with `listen: "mix"`, and compare blind with `audition_takes`
  (`anonymous: true`). Include "no counterline" as a candidate: the section without the new track.
- For each candidate say, with times in the clip: does the lead stay in front (`compare_tracks` `overlap` with the
  lead is a reason to listen, not proof), do the answers land in the gaps, does the line clash with the chords
  anywhere.
- Check the lead against its lock (`get_notes`: same ids, pitches, starts, lengths).

## 4. Keep

- Record the musician's pick apart from your assessment; keep it (`create_variations` `apply`), shape it
  (`write_controllers` CC 11 swells for a sustained line) and report the recovery (`list_changes`,
  `revert_changes`).
