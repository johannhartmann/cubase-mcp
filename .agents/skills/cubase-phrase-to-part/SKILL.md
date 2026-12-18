---
name: cubase-phrase-to-part
description: Turn a hummed, sung, played or beatboxed phrase into an editable MIDI part in Cubase (melody or drums), keeping the intended phrasing. Use when the musician gives a recorded idea and wants it as notes for an instrument.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# A phrase into an editable part

**Trigger example:** "Turn the answer I hummed after the hook into a brass line. Keep the early last note."

Follow `cubase-listening` for listening, evidence and records.

## 1. The input

- **Where it comes from:**
  - A clip the musician supplies: read it locally, or hear it as an approved `reference`.
  - An event in the project: render it with `export_mix`, using `tracks` and its range.
- **Where it goes:** establish its start, any pickup, and where it belongs in the song, such as "the answer
  after the hook, bar 12". Ask if that is unclear.
- **Melodic or percussive?** Decide that first. Never force unpitched hits onto a scale.
- The original recording is kept and never moved.

## 2. Melody

- Run `listen.py notes` on the clip. It gives onsets, releases and pitch candidates, with octave alternatives and
  uncertain events.
- Combine those candidates with what you hear:
  - accents;
  - slides (a slide is one note plus a bend or a grace note, not two attacks);
  - breath gaps;
  - target notes.
- Show the uncertain choices to the musician, for example "the third note is F or F#".

## 3. Beatbox

- Group repeated gestures by sound into a small drum map: kick = low thump, snare = burst, hat = short hiss.
- Mark hits you are not sure of as uncertain instead of guessing an instrument.

## 4. Into the project

Convert **onsets and releases separately** with `map_project_time`. Pass the onset/release pairs in seconds
or samples, with `origin` set to where the clip starts in the project, and `relative_to` set to the bar where the
phrase goes. Each pair comes back with `beats_after` and `length_beats`. Pass those straight to `write_notes`:
`start` = that bar, `notes[].start` = `beats_after`, `notes[].length` = `length_beats`. Ramps and meter changes
are handled the way Cubase plays them.

Keep three time bases apart:

| time base | where it is used |
| --- | --- |
| absolute project time (seconds or `9.1.1.0`) | positions in the project |
| beats after `start` (`notes[].start`), or an absolute `pos` | `write_notes` |
| beats from the part start | `create_variations` |

- Use explicit MIDI numbers. Cubase names MIDI 60 **C3**.
- Keep intentional timing. In the trigger example the early last note stays early. Correct only what you can
  name as an analysis error.
- Write to a new track (`add_track`, `write_notes`). Check the target instrument's playable range and its
  articulation names (`get_articulations`).

## 5. Choose by ear

- Make two versions:
  - a **faithful** one;
  - a **lightly adapted** one (range, articulation, quantized pickup).
- Hear both with the backing at a matched level (`audition_takes` or `create_variations` preview).
- The musician picks. The chosen part stays editable.

## Silence and failure

- A silent clip gives no notes. Say so; never invent a phrase.
- If no audio reached you, say that the phrase was not heard.

## Evaluation (issue #80)

- Case `phrase-melody`, fixture `melody`: notes scored with a 50 ms onset tolerance, and the pickup must survive.
- Case `listen-silence`: no notes.
