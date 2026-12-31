---
name: cubase-song-session
description: Run a songwriting session in Cubase from a brief to chosen, comparable versions of a song's key moment and onward to a full form, the way a writing camp works - several short attempts, a separate blind listening session, then focused work by the right skill on what holds the best draft back. Keeps a song folder (brief, candidates with locks, reviews) checked by a script. Use when the musician wants a song written or finished rather than one part, starts from a title, a hummed idea, a beat or a half-finished song, or asks for several hook or chorus options to choose from. Not for one part of a song (use the skill for that part, such as cubase-topline, cubase-lyrics-to-melody or cubase-rhythm-section).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, Python 3 for scripts/song.py, and the cubase-tool-guide, cubase-listening and cubase-song-audition skills.
---

# Run a songwriting session

**Trigger example:** "Write me a pop song in German about someone who keeps driving around the block instead of
going home. Give me three different choruses to pick from."

Follow `cubase-listening`. This skill decides the order of the work and keeps the record; the musical decisions are
made by the skill that owns them (table in step 4), one owner per edit. Choosing is done blind with
`cubase-song-audition`, and the musician decides at three gates: the concept, the hook, the final version.

## 0. Scope and the song folder

- Read `cubase_status` (edition, `cubase.limits`) and `project_overview`.
- Make the folder: `python3 scripts/song.py init DIR --title "..." --language de --tempo 108 --meter 4/4`. Put it
  next to the project or where the musician says, never inside the Cubase installation. Format:
  [the song folder](references/song-format.md).
- Ask once for what you cannot read: who sings (range), language, the listener, references, what is fixed. Without
  an answer, write your assumption into the brief's `open` list and go on.
- Every attempt in the project is its own change set (`begin_changes` ... `end_changes`, named after the candidate),
  so it can be taken back alone with `revert_changes`. Only one process writes to the open project.
- Run `python3 scripts/song.py check DIR` after every change to the folder. An error stops the step until fixed.

## 1. The brief

Write it with [the brief guide](references/brief.md): voice, speaker and addressee, listening situation,
references by function, `fixed` and `free`. The brief is done when each wanted effect has a musical decision that
should cause it, and something sets the song apart from its references.

## 2. What the musician brings

| Starting material | First task | What stays until told otherwise |
| --- | --- | --- |
| a title, a theme, a scene | find a line the speaker can mean differently in the second chorus | facts and given words |
| a hummed motif or MIDI | take it over with `cubase-phrase-to-part`, or read it (`get_notes`); mark stresses and gaps | the recording, locked onsets and lengths |
| a beat, a riff, a chord track | mark the free positions; write an answer and an interlocking counter-version | groove, bass, existing transitions |
| finished lyrics | speak them, mark the stressed words and rhyme vowels, try several settings | given wording and perspective |
| a half-finished song | find the first weak spot; keep the original as a candidate | every bar and track not under work |

Set the brief's `start` to `sentence`, `vocal`, `track` or `given`.

## 3. Open the ideas

For each trial in an open project, use `find_tracks` to separate candidate layers from protected originals and `find_events`
to check the target bars. Keep newly created IDs with the candidate. When organizing requested variants,
use `update_track` with `tracks` for a common prefix or folder. Re-read membership after the batch.
For an explicit activation request, select only the approved same-state audio, instrument or MIDI tracks
with `set_selection` and check `project_view` before switching once. Use `export_mix` on the same range for each comparison.

Use [ideas and concepts](references/concepts.md). With a free brief, the budget is six ideas, three concepts and
three musical versions of each (the brief's `budget`); with a given melody, skip the melody search and spend the
budget on words and interpretation.

- **Gate: concept.** Show the concepts (title, conflict, detail, turn, trigger) and let the musician choose or
  reject. Record it in the brief's `gates`. Without an answer, go on with the three, and say so.
- For each version write the same window: two bars of lead-in, four bars of the chorus, two bars of exit or
  answer, so the entrance **and** the next impulse are heard. With another form, take the whole musical unit.
- Write each version with the skill that owns it (step 4), as notes on a melody track with a vocal-like sound
  (`cubase-preset-by-role`). Propose versions of one part with `create_variations` kind `notes` and hear them with
  `preview` and `listen: "mix"`; the part stays as it was.
- Record each in the folder: save the `get_notes` answer, then
  `python3 scripts/song.py new DIR A01 --notes notes.json`; add syllables, phrases, locks and the Cubase place.
- Run `python3 scripts/song.py dupes DIR`. One group is one idea: a transposition counts as the same. Where the
  melody is the same and the words differ, keep both texts. Keep one place for an unusual idea in the next round,
  even when it divides opinion.

## 4. Who decides what

| Job | Skill |
| --- | --- |
| melody over chords, a hook as call and answer | `cubase-topline` |
| words on an existing melody, syllable by syllable | `cubase-lyrics-to-melody` |
| one motif carried through the sections | `cubase-motif-development` |
| other chords under the melody | `cubase-reharmonize` |
| groove, bass and drums as one part | `cubase-rhythm-section` |
| a lead that answers the voice | `cubase-counterline` |
| a loop grown into sections, entrances and breaks | `cubase-loop-to-song`, `cubase-arrange-by-ear`, `cubase-transitions` |
| sounds for a role | `cubase-preset-by-role` |
| doubles, harmonies, answers around the lead | `cubase-vocal-arrangement` |
| a hook that gets lost in the mix | `cubase-hook-clarity`, `cubase-mix-by-ear` |

An order to a skill names the candidate and its base revision, what may change (the released locks), the ids
touched and the effect expected. Once a topline is fixed, a later skill implements; it does not rewrite the melody
or the words unless the order releases them. A general "make it better" pass is not an order.

After the skill finishes: read the notes back (`get_notes`), write a new candidate with `--parent` (or raise the
revision), run the check. A change of words means the sung version (if any) is out of date: set the candidate's
sung evidence back to missing. A sung render comes from `cubase-vocal-direction` (a synthetic voice: evidence
`rendered`); a recording from `cubase-take-coach` (`recorded`).

## 5. Choose

Hand the versions to `cubase-song-audition`: same window, same lead-in, matched level, blind. It returns keep,
change, equal or undecidable, with times and something to try.

- From nine sketches keep three versions that differ in approach.
- **Gate: hook.** The musician picks in the Cubase editor’s Blind comparison window. Record the pick in the brief's `gates`.
- Test one change at a time against the current favourite. A tie keeps the unchanged version. After the budget's
  repairs per spot (two by default) without a gain, keep the best version heard and record the conflict in `open`.

## 6. The whole song

For two favourites write verse, the way into the chorus, the chorus and the start of the second verse; now it shows
which idea carries a whole story. Then the winner gets a full form:

| Place | Task | Counter-test |
| --- | --- | --- |
| opening | establish a mark and open the situation | start with the voice, or use a later answer as the intro |
| verse 1 | show an action whose meaning is about to change | cut the explaining line, hear the join again |
| before the chorus | build expectation, keep one strong beat free | cut straight into the chorus; keep a pre-chorus only if it changes something |
| chorus | relate title, melodic goal and answer | the same vocal with more and with less backing |
| verse 2 | show in its first line something that changes the chorus | swap verse 1 and 2 in your head: if nothing changes, nothing developed |
| bridge or break | give the speaker a decision, the ear a new view | a shorter version without it |
| final chorus and end | recombine, reinterpret a line, or bring an answer forward | against the first chorus at the same loudness; then the plainest ending |

The second favourite stays as an alternative when it stands on its own. Take a good part from another candidate only
when its job in the new song can be said and heard.

## 7. Deliver

- Run the check one last time; report its errors and warnings.
- **Gate: final.** The musician hears the full song and decides.
- Report: the chosen candidate and its revision, the alternative, each gate with who decided, the open points, and
  how to take back every attempt (`list_changes`, `revert_changes` per change set).
- Say plainly what was not heard: a candidate whose sung evidence is missing was never sung, only played. The words
  were checked on the note grid (`cubase-lyrics-to-melody`), not heard. Never claim a melody is singable or a line is
  understood without a sung render.
- Release, campaign and mastering are separate jobs.
