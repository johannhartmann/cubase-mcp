---
name: cubase-phrase-to-part
description: Turn a hummed, sung, played or beatboxed phrase into an editable MIDI part in Cubase (melody or drums), keeping the intended phrasing. Use when the musician gives a recorded idea and wants it as notes for an instrument. Not for a melody written over chords (use cubase-topline) or the parts of a finished recording (use cubase-rebuild-reference).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# A phrase into an editable part

**Trigger example:** "Turn the answer I hummed after the hook into a brass line. Keep the early last note."

Follow `cubase-listening` for listening, evidence and records.

## 1. The input

- **Where it comes from:**
  - A clip the musician supplies: read it locally, or hear it as an approved `reference`. To line it up with the
    song, put it on a new audio track with `import_audio` at the position the musician names.
  - For an event in the project, find the source with `find_tracks`, then use `find_events` with
    `kind: "audio"` to identify its bounds. Render that track and range with `export_mix`. If silent,
    check `trace_signal` before inferring a rest. Keep the original track unchanged.
- **Where it goes:** establish its start, any pickup, and where it belongs in the song, such as "the answer
  after the hook, bar 12". Ask if that is unclear.
- **Melodic or percussive?** Decide that first. Never force unpitched hits onto a scale.
- The original recording is kept and never moved. Compare its `start`, `end` and `start_s` in `project_overview`
  before and after your edits.
- Group the edits with `begin_changes` / `end_changes`, stay inside the range and tracks the musician named, and
  keep each result's `recovery`.

## 2. Melody

- For MCP-only work, use the pinned waveform for note starts and releases and the spectrogram for
  sustained pitches. Check the octave against the harmonic pattern. Flag ambiguous pitches before writing
  MIDI and verify the resulting pitches, positions and lengths with `get_notes`.
- When local analysis is allowed, run `listen.py notes` on the clip. It gives onsets, releases and pitch candidates, with octave alternatives and
  uncertain events.
  - Take the **`midi` number** for `write_notes`; the helper's `name` follows Cubase (MIDI 60 = "C3").
  - It reports one pitch per note, from the note's steady middle. A slide shows as a long note whose `cents` are
    off. To find where it lands, run `notes` again with `--from` / `--to` around the note's end.
- Combine those candidates with what you hear:
  - accents;
  - slides (a slide is one note plus a pitch bend from `write_controllers`, or a grace note, not two attacks; the
    bend range depends on the instrument);
  - breath gaps;
  - target notes.
- Show the uncertain choices to the musician, for example "the third note is F or F#".

## 3. Beatbox

- Collect every hit first. `listen.py notes` lists sounds shorter than about 30 ms (often a hat) apart, in
  `short_hits`, without pitch. Check the count against `preview_audio`'s `summary.onsets_s` on the render.
- Group repeated gestures by sound into a small drum map: kick = low thump (a low pitch candidate), snare = burst
  (no clear period), hat = short hiss (often in `short_hits`). Use the note numbers of the
  target kit; General MIDI kits use 36 kick, 38 snare and 42 closed hat.
- Mark hits you are not sure of as uncertain instead of guessing an instrument: leave them out of the part, and
  list their times for the musician to decide.
- A drum instrument needs a kit: `Groove Agent SE` loads empty, so load a kit with `load_preset`. Samples load in
  the background, so a render straight after can be silent. Check `summary.silent` and render again.

## 4. Into the project

Convert **onsets and releases separately** with `map_project_time`. Pass the onset/release pairs (`{start,
end}`) in seconds or samples, with `origin` set to where the clip starts in the project, and `relative_to` set to
the bar where the part starts. Each pair comes back with `beats_after` and `length_beats`. Pass those straight to
`write_notes`: `start` = that bar, `notes[].start` = `beats_after`, `notes[].length` = `length_beats`. Ramps and
meter changes are handled the way Cubase plays them.

- **A pickup** comes before the downbeat. Set `relative_to` to the bar the pickup falls in, so that no
  `beats_after` is negative: `write_notes` refuses a note before `start` that lies in no part.
- **A phrase that goes somewhere else** than where the clip sits: map against the clip's own placement (`origin`
  and `relative_to` in the clip's bars), then write with `start` = the target bar.
- **The tempo changes later:** the MIDI keeps its bars, but an audio event keeps only its start bar and plays in
  seconds. Map again after a tempo change.

Keep three time bases apart:

| time base | where it is used |
| --- | --- |
| absolute project time (seconds or `9.1.1.0`) | positions in the project |
| beats after `start` (`notes[].start`), or an absolute `pos` | `write_notes` |
| beats from the part start | `create_variations` (`source.from` gives the part start) |

`write_notes` creates a part over whole bars, so the part start can lie before your `start`. Convert between the
two before you write `create_variations` notes.

- Use explicit MIDI numbers. Cubase names MIDI 60 **C3**.
- Keep intentional timing. In the trigger example the early last note stays early. Correct only what you can
  name as an analysis error.
- Write to a new track (`add_track`, then `load_preset` or `set_instrument`, then `write_notes`). Read it back
  with `get_notes`.
- Check the target instrument's playable range. No tool reports it: use the instrument's known range, say which
  you used, and move or report notes outside it.
- Check its articulation names with `get_articulations` (Cubase Pro only: in other editions
  `features.articulations` in `cubase_status` is `unavailable`, so write the articulation as note lengths and
  velocities and say so). A track without an expression map is refused. Then
  `set_expression_map` with `from_instrument: true` makes one, but only for presets that offer articulations;
  otherwise say there are none. Write the names you use with `set_articulations`.

## 5. Choose by ear

- Make two versions:
  - a **faithful** one;
  - a **lightly adapted** one (range, articulation, quantized pickup).
- Hear both with the backing at a matched level:
  - Write the faithful one, then call `create_variations` on its part with `kind: "original"` and a
    `kind: "notes"` candidate for the adapted one. Then call it again with `preview` and `listen: "mix"`.
  - The preview files are not level matched. Give them to `audition_takes` `prepare`, then hear each take with
    `preview_audio(audition, take)`.
  - Mute the source audio track with `set_mixer` for the preview if it would mask the part. Restore it after.
- The musician picks. `create_variations` `apply` keeps that candidate (controllers stay), and the part stays
  editable.

## Silence and failure

- A silent clip gives no notes. Say so; never invent a phrase.
- If no audio reached you, say that the phrase was not heard.
