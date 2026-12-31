---
name: cubase-listening
description: Listen to a Cubase passage or an approved reference through MCP for Cubase and say what is heard with evidence. Use when a task needs the audio itself (a render, an audition take, a reference excerpt), not just numbers, or before any other Cubase skill that judges sound. Not for choosing between versions of a song (use cubase-song-audition) or fixing a mix problem (use cubase-mix-by-ear); those skills follow this one.
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide skill. scripts/listen.py needs Python 3 (standard library only).
---

# Listening through MCP for Cubase

This is the shared workflow for skills that judge sound in a Cubase project, for example a mix problem, a take or a
preset. Other Cubase skills follow it before they decide anything by ear.

## What counts as listening

Only an **audio content block** that reached you counts. Each of these is *not* evidence that you listened:

- a file path;
- `media.sent: true`, which only says the extension sent the block;
- a text summary;
- your own description of a clip.

If no audio block arrived, open `media.file` from the same answer once, with your client's own tool for reading
files: it is this excerpt, compressed, on this computer, and some clients pass sound to the model only that way.
That counts if the audio itself arrives, not text about it or bytes a script reads. If it works, hear every further
excerpt the same way. If nothing arrives that way either, say so, work from measurements only, and name what remains
unheard.

## Setup

1. Check that the MCP for Cubase tools are there: call `cubase_status`. Without them, Cubase is not running, the
   extension is off, or the client is not connected to `http://127.0.0.1:7720/mcp`. Say which, and stop.
2. A tool or argument that a Cubase skill names is missing: the skills and the extension are of different versions.
   Tell the musician to update both, and do not work around it. The helper `scripts/listen.py` needs only Python 3
   and its standard library: no packages, models or downloads.
3. Smoke test (issue #72):
   - Render two bars with `export_mix`.
   - Call `preview_audio` with `kind: "audio"`, `media: true` and the render's `revision`.
   - Check that an audio block arrived. If your client keeps only structured content, add
     `result_mode: "content_only"`.
   - In Code Mode, take the block with `result.content.find(b => b.type === 'audio')` and pass it to `audio(...)`.
     If there is none, open `media.file` as above, or report the missing block. Never infer from your own
     answer that the audio was delivered.

## The Cubase edition

Read `cubase_status` once before you plan. The server checks the edition; the plan has to fit it.

- `cubase.edition` names it: `pro`, `artist`, `elements`, `ai`, `le` or `unknown`.
- `features` marks what the edition lacks as `unavailable`; `diagnostics` gives the reason. Expression Maps and
  articulations work only in Cubase Pro. In the other editions their tools refuse and change nothing.
- `cubase.limits` gives the insert slots and sends per channel and the tracks per type (`null`: no limit). Cubase
  Elements, for example, has 8 insert slots and 24 instrument tracks.
- Count what a plan needs against those limits before the first change. Every trial track counts, and so does
  every preview track that `audition_sounds` adds. Over a limit, the call is refused: plan fewer trials, or ask the
  musician which track or slot to reuse.
- Say in the report which edition the work ran in, and what you did instead of an unavailable feature.

## The workflow

1. **Locate.** Read `project_summary` (sections, locators) and `get_selection`. Name the passage in bars
   (`9.1.1.0` to `11.1.1.0`). Keep it short: a word, a fill, an entrance.
   For a named source, narrow `find_tracks` by folder or output and use `find_events` on the returned IDs
   to locate the attack and its lead-in. Leave the selection alone. If a render is unexpectedly silent,
   use `trace_signal` on the source channel. Check its main path, automation and separate sends before
   interpreting a missing sound. A route alone cannot tell you what reached the listener.
2. **Render the passage.** Call `export_mix` with `from` and `to`, adding `tracks` for a solo view. Keep the `file`
   and `revision` it returns.
3. **Hear it.** Call `preview_audio` with `file`, `revision`, `kind: "audio"`, `media: true`, and `from_bar` /
   `to_bar` or `offset_s` / `length_s` (up to 30 s).
   - Forward only the audio block to the model. No block: open `media.file`, as above.
   - The text gives the bar lines inside the clip: use them to say *where* something happens.
4. **Measure what you heard.**
   - `analyze_audio` gives levels and bands.
   - `scripts/listen.py notes <wav>` gives onsets, releases and pitch candidates.
   - Before calling a pitch exact, check its fundamental and octave against a measurement of the same
     passage. For MCP-only work use `preview_audio` with `kind: "spectrogram"` on the pinned revision.
     Check timing separately in the waveform. A spectral centroid describes brightness and can differ
     from the fundamental. Mark unresolved notes as estimates.
   - A measurement supports or questions what you heard. It never replaces listening.
5. **Compare fairly.** Two clips are compared over one range, at an explicit gain, without clipping:
   - `scripts/listen.py ab A.wav B.wav --out DIR` does this and states the gains.
   - An audition take from `preview_audio(audition, take)` already carries its matched gain (#76). Do not match
     it again.
6. **Write a listening record** for each finding (`scripts/listen.py record …` checks it):

| field | what |
| --- | --- |
| `source`, `revision` | the render, audition take or reference id, and its revision |
| `clip_offset_s` | the time in the clip heard |
| `time` | project position or seconds, or reference seconds; say which |
| `bar_anchor` | optional: a bar line in the clip and its label |
| `observed` | what was heard, in musical words |
| `measurement` | the number behind it, and the tool that gave it |
| `uncertainty` | what could make it wrong |
| `next` | the comparison that would decide it |

7. **Keep the original.** Never overwrite the unprocessed render. Every comparison refers back to it by revision.

## Sources

| source | how | limits |
| --- | --- | --- |
| a render | `export_mix`, then `preview_audio(file, revision)` | the open project only |
| an audition take | `audition_takes` prepare (`anonymous: true` keeps it blind), then `preview_audio(audition, take)` | the musician's pick reveals it, not yours |
| a reference | the musician approves it in the MCP for Cubase editor; then `preview_audio(reference)` | its own seconds, no project bars |
| an arranger chain | `export_mix(arranger_chain)`, then `preview_audio(file, segment)` | hard cuts at jumps, so tails end there |

## The helper's methods and their limits

- **`notes`:**
  - Onsets and releases come from the level envelope, made sample-accurate at a tenth of each note's peak.
  - Pitch comes from YIN over the steady middle of each note. Candidates include the octaves above and below,
    because the method usually errs by an octave.
  - Several tones at once (a chord or overlapping notes) are marked `uncertain`, not resolved.
  - It works for isolated, mostly monophonic notes. Notes less than about 20 ms apart merge.
  - Sounds shorter than about 30 ms (hats, clicks) come back in `short_hits`, with times but no pitch.
  - Note names follow Cubase (MIDI 60 = C3). Write the `midi` number, not the name.
- **`ab`:**
  - Linear resampling is fine for judging, but not for null tests.
  - The louder clip comes down to the quieter one, never up. Both are lowered further if one would peak above
    -1 dBFS.
- **Not included: beat and downbeat tracking, source separation and polyphonic transcription.**
  - They need model weights and packages, which this skill does not download or install.
  - Use them only if the musician has installed them and approved it, and note their licenses.
  - Without them, ask Cubase. `project_summary` gives the tempo and bar lines, and solo renders separate
    instruments better than any separation model.

## Privacy and cost

- Process only audio the musician approved: renders of the open project, auditions and approved references.
- Temporary files stay local, in a temporary folder that is removed afterwards. Nothing is uploaded.
- A live model test plays real audio to a model, and that costs money. Keep such tests out of default CI.
  `tests/listen_helper_test.py` covers the helper with synthetic signals, and its answer key never reaches a
  listener's prompt.

## Musical consistency of a solo voice

Use three independent unchanged renders with `measure_render_variation` on one Omnivocal track, or three independent files with `vocal: true`. Read `variation.musical_consistency` only for valid comparisons. Inspect all pairs for pitch spread in cents, envelope timing and similarity, local level, loudness and spectral centroid. These are screening thresholds, not a listening verdict. The timing estimate measures a global envelope shift in 10 ms steps within ±100 ms, not individual phoneme boundaries.

For `review`, compare matching excerpts including `largest_level_difference_s` and listen for changes in accent, vowels, note transitions or missing words. Octave estimates can follow a harmonic. For `insufficient_evidence`, report what could not be measured. A `consistent` screen cannot prove lyric fidelity. Keep `null_test` out of musical scoring. Use exact equality only for a technical check such as stem reconstruction.
