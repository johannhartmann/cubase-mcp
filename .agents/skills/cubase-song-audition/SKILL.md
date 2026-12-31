---
name: cubase-song-audition
description: Compare versions of the same song moment (choruses, hooks, verses, endings) in Cubase blind and level-matched, in separate passes - first the audio alone, then against the brief, then in another order with an unchanged control - place every weakness at a time in the clip, narrow its cause with one counter-test, and return keep, change, equal or undecidable with one concrete revision to try. Use when several song versions or ideas must be chosen between, when a session asks which chorus works, or before keeping a change to a song. Not for choosing an instrument sound (use cubase-preset-by-role) or a mix change on one passage (use cubase-mix-by-ear).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills. Works with the song folder of cubase-song-session.
---

# Audition song versions

**Trigger example:** "Here are three choruses for the song. Which one works, and why? Don't tell me what you think
I want to hear."

Follow `cubase-listening`: judge only audio you received, and if no audio block reached you, say so and stop at what
the project data shows. This skill compares and diagnoses; it changes nothing in the project while it judges. A
repair is an order to the skill that owns that decision (`cubase-song-session`, step 4).

## 0. What is compared

- Two to seven versions of the **same moment**: the same window (lead-in, section, exit), the same tempo, the same
  backing except what the version changes. A later entrance keeps its extra waiting time inside the clip.
- Render each in context: `create_variations` with `preview` and `listen: "mix"` (each candidate written, rendered
  and undone), or `export_mix` over the window after writing a version inside its own change set. For a vocal next
  to an arrangement, `render_contexts` gives the mix, the part alone and the mix without it.
- Add **controls** when you prepare (step 1): an identical copy of one version, and a copy that differs only in
  level. The listener should prefer neither over its source.
- Two renders of the same passage can differ a little (free-running synths, random modulation): before calling a
  difference between two versions real, measure that spread with `measure_render_variation` on two unchanged renders.
- Give every version the same number of plays. Note the first impression apart from the impression after repetition.

## 1. Prepare blind

`audition_takes` `prepare` with the renders (file and revision, and for previews the candidate with its proposal
revision), `anonymous: true` and `controls`, for example `[{"kind": "copy", "of": 1}, {"kind": "gain", "of": 2,
"gain_db": -3}]` (two to seven versions plus controls, at most eight takes). The server makes the controls, hides
them among the takes, matches levels (it only turns down, so a level-only copy plays at its source's level), shuffles
once and names the takes only by number and letter. Hear each take with `preview_audio` (audition, take). Do not
match levels again, and do not look up which file a take is.

## 2. Pass one: the audio alone

If your client can open a fresh session or sub-agent, give it only the audition id and these questions; otherwise
say in the review that this pass already knew the brief. For each take, with times in the clip:

- the words actually understood (write what you hear, not the intended line);
- the leading figure: what carries the moment (voice, riff, bass, a sound);
- the moment the section changes, in seconds;
- what you would remember after one play.

Compare the understood words with the intended lines only afterwards. A word not understood may be the listener's
limit as much as the song's: say which you think it is.

## 3. Pass two: against the brief

Now read the brief and the candidates' intended lines. Judge each take on separate points, each with a time and a
counter-proposal that can be tested:

| Point | Question |
| --- | --- |
| speaker | does the voice sound like the person in the brief, in that situation? |
| words | is the title understood at the first entrance? |
| line | does the melody reach its goal where the section peaks? |
| answer | does the instrumental answer leave the voice room, or compete with it? |
| repetition | does the second time add something, or only repeat? |
| voice | does it sit in the singer's range, with the high note on a singable vowel? |

Record your preference per take with `audition_takes` `vote` and its feedback: only for takes you heard.

## 4. Pass three: another order, and the control

- Prepare another round with `round_of` and the first audition's id: the same takes and controls, every one in
  another place. Judge it in a fresh pass, without reading pass two, and vote again.
- After the musician's pick (in any round), `reveal` a round. `rounds_compared` says per voter whether the same
  version was preferred in every round (stable) or the preference followed the place (unstable): an unstable
  comparison decides nothing. `control_checks` shows each control against its source: a split vote, or a
  difference you described between two takes that are the same music, discards the whole run. Say so.

## 5. Diagnose with one counter-test

| Observation | Counter-test | Who works on next |
| --- | --- | --- |
| the title word is misheard in the mix | hear the same syllable in the part alone (`render_contexts`); then move only the competing attack | understood alone: arrangement or mix; not understood alone: pronunciation or words |
| the chorus only sounds louder | level-matched, the same lead over both backings | arrangement first; without melodic contrast, composition |
| the hook works as a loop, the song drops after it | hear four bars before to four bars after the start of verse two | new information or a reaction in the words first, then the instrumentation |
| the second take always wins as second clip | reverse the order, add the identical control | the judgment is corrected, the song stays as it is |

Test one change at a time against the current favourite. A tie keeps the unchanged version.

## 6. Decide and record

- **The musician picks** in the Cubase editor’s Blind comparison window; `audition_takes` `status` shows the pick, `reveal` what
  each take was. Record their pick apart from your assessment. Before their pick a blind audition stays blind: report
  your votes by take number and wait.
- Keep project metadata out of the blind passes. Only after the choice is revealed, and only if the
  project still corresponds to that take, use `find_events` to locate a disputed entrance or `trace_signal`
  to investigate a missing layer. Record the evidence separately from the original vote. Leave routing,
  selection and levels untouched.
- The outcome is one of: keep (the current version stays), change (one named revision to try), equal, undecidable.
  The older version may win.
- Write the review into the song folder (`reviews/`, format in `cubase-song-session`) and run its check.
- Say what this cannot tell: a model or one listener hearing a clip measures how clear and striking it sounds now,
  not whether people remember it a day later or whether it will succeed.
