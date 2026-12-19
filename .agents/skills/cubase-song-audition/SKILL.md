---
name: cubase-song-audition
description: Compare versions of the same song moment (choruses, hooks, verses, endings) in Cubase blind and level-matched, in separate passes - first the audio alone, then against the brief, then in another order with an unchanged control - place every weakness at a time in the clip, narrow its cause with one counter-test, and return keep, change, equal or undecidable with one concrete revision to try. Use when several song versions or ideas must be chosen between, when a session asks which chorus works, or before keeping a change to a song.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill. Works with the song folder of cubase-song-session.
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
- Add one **control**: a second render of one version, unchanged. Two renders of the same passage can differ a
  little (free-running synths, random modulation): measure that spread with `measure_render_variation` over the same
  range before calling any difference real.
- Give every version the same number of plays. Note the first impression apart from the impression after repetition.

## 1. Prepare blind

`audition_takes` `prepare` with the renders (file and revision, and for previews the candidate with its proposal
revision), `anonymous: true` and the control among them. The server matches levels (it only turns down), shuffles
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

- Prepare the same renders again (`prepare` shuffles anew) and judge in a fresh pass, without reading pass two.
- After the musician's pick, `reveal` both auditions. If your preference follows the order rather than the version,
  mark the comparison unstable. If the control pair got a preference, or you described a difference between them
  beyond the measured spread, discard the whole run and say so.

## 5. Diagnose with one counter-test

| Observation | Counter-test | Who works on next |
| --- | --- | --- |
| the title word is misheard in the mix | hear the same syllable in the part alone (`render_contexts`); then move only the competing attack | understood alone: arrangement or mix; not understood alone: pronunciation or words |
| the chorus only sounds louder | level-matched, the same lead over both backings | arrangement first; without melodic contrast, composition |
| the hook works as a loop, the song drops after it | hear four bars before to four bars after the start of verse two | new information or a reaction in the words first, then the instrumentation |
| the second take always wins as second clip | reverse the order, add the identical control | the judgment is corrected, the song stays as it is |

Test one change at a time against the current favourite. A tie keeps the unchanged version.

## 6. Decide and record

- **The musician picks** in the companion's Auditions page; `audition_takes` `status` shows the pick, `reveal` what
  each take was. Record their pick apart from your assessment. Before their pick a blind audition stays blind: report
  your votes by take number and wait.
- The outcome is one of: keep (the current version stays), change (one named revision to try), equal, undecidable.
  The older version may win.
- Write the review into the song folder (`reviews/`, format in `cubase-song-session`) and run its check.
- Say what this cannot tell: a model or one listener hearing a clip measures how clear and striking it sounds now,
  not whether people remember it a day later or whether it will succeed.
