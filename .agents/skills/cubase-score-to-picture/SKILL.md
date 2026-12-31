---
name: cubase-score-to-picture
description: Fit music to picture cues in Cubase. Turn the musician's hit points (timecode or seconds) into markers, choose a tempo map so the important hits land on strong beats, and check that the music's events happen at the cue times. Use when the musician scores a film, game trailer or ad and gives the times where something must happen. Not for a song's own transitions without picture (use cubase-transitions).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills. The agent does not watch the video; it works from the cue times the musician gives.
---

# Score to picture

**Trigger example:** "The door slams at 00:00:12:08, the car appears at 18.5 s and the cut to black is at 31 s.
Find a tempo so these land on downbeats, and put a hit on the door slam."

Follow `cubase-listening`. The cues come from the musician: this skill never claims to have seen the picture. If no
audio block reached you, say so and name what remains unheard.

## 0. Scope

- Read `cubase_status` and `project_overview` (tempo, meter, a video track if there is one).
- Collect the cues as a list: time (seconds or timecode; ask for the frame rate with timecode and convert, for
  example 12 s + 8 frames at 25 fps = 12.32 s), what happens, and how important it is (must hit, should hit,
  approximate). Ask where the picture starts in the project (the origin, usually the project start).
- Ask what is fixed: an existing tempo, music already written. Without an answer existing notes keep their bars and
  only the tempo map may change, with the musician's OK.
- Open a change set (`begin_changes`) before the first edit and close it (`end_changes`) after the last.

## 1. Mark the cues

- For each cue, query `find_events` with a short seconds-based window around the hit. Check the
  start of overlapping clips against the picture and recheck after any tempo-map edit. If requested,
  select the verified event IDs with `set_selection` and check `project_view` before zooming.

- `write_markers` with `add`, one marker per cue at its time (`pos` in seconds, for example "12.32s"), named after
  the event ("Door slam"). A scene with a beginning and an end gets a cycle marker (`pos` and `end`).
- `map_project_time` with the cue times in seconds (and `origin`) gives each cue's bar and beat under the current
  tempo map. Report how far each important cue is from the nearest beat and downbeat.

## 2. Find a tempo map

- For one tempo: the time between two important cues must be a whole number of beats (or of bars, for downbeats).
  For cue gaps d1, d2 ... seconds, try tempos where each d x bpm / 60 is near a whole number; list the two or three
  best tempos in the musician's range with each cue's error in milliseconds (under about 40 ms reads as on the beat;
  frame-accurate is under one frame).
- Where no single tempo fits, change tempo between scenes (`set_tempo` with `at` and `until` per scene) or bend into
  a cue with a short ramp (`ramp: true`) before it; a meter change (`set_time_signature`, an added 2/4 bar) can absorb
  the remainder before a hit.
- Apply the chosen map (`set_tempo`; bars keep their positions, notes move with the tempo) and run
  `map_project_time` again: every must-hit cue now lands on the beat or downbeat planned, within the stated error.
- Markers keep their bar too, so after every tempo change the cue markers are no longer at their cue times. Move
  each one back (`write_markers` `update` with its id and `pos` in seconds) and read them again (`get_markers`).

## 3. Write to the cues

- Put the musical event on each cue: a hit (`write_notes` on a percussion or brass track at the cue's position), a
  change of section or harmony (`write_chords`), a stop (a rest across all parts) or a swell ending on it
  (`write_controllers` ramp ending at the cue).
- Phrases that lead into a cue start a whole number of bars before it, so the hit is a downbeat of the music too.

## 4. Check by ear and by time

- Render the passage around each must-hit cue (`export_mix` with `from` / `to`, one bar either side). Find the
  event's attack in the render (`listen.py notes`, or `analyze_audio`'s timeline) and convert it to project time
  (`map_project_time` with the render's start as `origin`); report its distance from the cue in milliseconds.
- Listen whether the music around it sounds forced (a sudden tempo jump, an odd bar) and say where, with times in
  the clip.
- Report a table: cue, time, bar.beat, measured attack, error, the musical event; then the recovery (`list_changes`,
  `revert_changes`; the tempo changes are undo steps of the set).
