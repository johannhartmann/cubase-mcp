# Agent skills

`.agents/skills/` holds skills in the [Agent Skills](https://agentskills.io/specification) format: each is a folder
with a `SKILL.md` (name, description, compatibility) and, for `cubase-listening` and `cubase-song-session`, a
`scripts/` helper. Nothing in
them is written for one client: any agent that loads Agent Skills and calls MCP tools can use them, and [audio support](clients.md#can-the-assistant-hear-the-music) varies by client. `cubase-tool-guide` is the map: which tool for which task, the rules
every change follows, and which skill takes over. The other skills are workflows: they decide what to
listen for, how to read what it hears, and which alternative to try. MCP for Cubase itself only provides project
state, renders, previews, auditions, edits and recovery. No model, credentials or music-analysis dependencies
run inside Cubase.

## Project and mixer tasks

The [tool guide](../.agents/skills/cubase-tool-guide/SKILL.md) covers selection, scope, batch limits and recovery.
The individual skills use these operations when needed.

| Task | How the skills use Cubase |
|---|---|
| Locate a phrase or a cue | `find_tracks` narrows the sources. `find_events` locates overlapping clips and note attacks. Check pickups and sustained notes before editing. |
| Organize an entire session | `cubase-organize-project` matches existing folders and colors by ID. Preview `update_track` with `layout`, then apply with the returned `revision` and verify. |
| Inspect an arrangement | Use `set_selection` and `project_view` for a requested view change. Batch `update_track` for a common folder or prefix on approved parts’ tracks. |
| Evaluate a take or prepare stems | Check `trace_signal` and compare isolated audio with the mix. Coaching and critique leave the project unchanged. Keep routing and event identities hidden during blind votes. |
| Balance a vocal stack or instrument family | Use `adjust_levels` for relative offsets. Pass `tracks` to `set_mixer` for one absolute target. Exclude protected leads and avoid applying the same gain to a group twice. |
| Diagnose processing differences | Compare slots and preview transfers with `manage_inserts`. For matched channels, use `tracks` with `set_insert`, `set_channel_eq` or `set_send`. Verify each result and listen to a fresh render. |

See the [workflow examples](capabilities.md#project-and-mixer-workflows). To check a local build in Cubase,
run `python tests/skills_test.py --live` from the same checkout. This reads the bundled files over MCP and
checks the content, hashes, metadata and tool references. It leaves the project unchanged.

For editing tests, use a fresh, empty, unsaved project with command and discard permissions.
`python tests/live_workflows.py` exercises selection, navigation, batches and insert transfers with DJ-Eq.
`python tests/live_workflows.py --musical` uses two Retrologue tracks and DJ-Eq to check an isolated accent,
a shared level offset and recovery. It prints the render files and revisions for listening. The scripts
remove their test tracks. Close the scratch project without saving.

## Installing

They come with the plugin ([clients.md](clients.md)), with `install.sh --skills`, or over MCP from the running server. For a client with a skills folder of its own, copy or link the folders
there, for example from the installed extension:

```bash
for d in ~/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3/Contents/Resources/skills/*/; do ln -s "$d" /path/your/client/loads/skills/from/; done
```

(`/Library/Audio/…` after the `.pkg`.) Take `cubase-tool-guide` and `cubase-listening` with any other skill: they
rely on their rules. The agent
also needs MCP for Cubase connected as an MCP server.

### The listening helper

`cubase-listening/scripts/listen.py` uses the Python 3 standard library only (nothing to install, nothing leaves the
machine) and reads WAV files. Every answer is JSON on stdout. It gives candidates to check by ear, never the answer:

| Command | What it gives |
| --- | --- |
| `listen.py notes FILE.wav [--from S] [--to S]` | Onsets, releases and MIDI pitch candidates of isolated notes, named the Cubase way (MIDI 60 = C3). A legato line is split where its pitch steps. Hits shorter than 30 ms (hats, clicks) are listed in `short_hits`; overlaps are marked uncertain. |
| `listen.py ab A.wav B.wav [--from S] [--to S] [--out DIR] [--no-match]` | Two WAVs over one common range, with explicit gains and no clipping, to compare |
| `listen.py record …` | A listening record (see the skill), checked and printed as JSON |

`tests/listen_helper_test.py` (in CI) tests it with synthetic signals.

## The skills

| Skill | For |
| --- | --- |
| `cubase-organize-project` | Sort, name and color tracks using existing project conventions while protecting the mix |
| `cubase-tool-guide` | Start here: which tool for which task, the rules every change follows, what to do when a call fails, which skill takes over |
| `cubase-listening` | The base: how to render, hear, measure and record evidence, and what to say when no audio arrives |
| `cubase-arrange-by-ear` | An entrance that should land harder by arrangement, not by level |
| `cubase-rebuild-reference` | A passage of a recording rebuilt as separate editable parts |
| `cubase-phrase-to-part` | A hummed, sung or beatboxed idea turned into a MIDI part |
| `cubase-mix-by-ear` | A masked word or a muddy passage: cause found, smallest change tried |
| `cubase-preset-by-role` | A preset chosen by how it plays under the vocal or in its role |
| `cubase-audio-cleanup` | Attenuate noise between phrases and adjust event levels across linked mics |
| `cubase-comping` | Compare recorded takes and build an editable audio comp with native crossfades |
| `cubase-take-coach` | One performance note per recorded take; observes only |
| `cubase-orchestrate` | A piano sketch arranged for strings, winds and brass |
| `cubase-adapt-reference` | A reference's production decision applied with the song's own material |
| `cubase-vocal-arrangement` | Doubles, harmonies and answers around a lead, with cues and guide MIDI |
| `cubase-synth-match` | A synth sound moved toward a reference through reversible parameter trials |
| `cubase-hook-clarity` | Whether a weak hook is caused by the tune or by the accompaniment |
| `cubase-transitions` | Fills, breaks and effect throws into a section |
| `cubase-reharmonize` | Two or three other chord paths (or a modulation) under a fixed melody, on the chord track |
| `cubase-loop-to-song` | A looping idea grown into a song form on the arranger track, checked at every join |
| `cubase-rhythm-section` | A bass line and drums for a progression, the bass locked to the kick |
| `cubase-topline` | Melody candidates over existing chords, optionally set to given lyrics |
| `cubase-lyrics-to-melody` | Lyrics in a character's voice fitted to an existing melody, syllable by syllable |
| `cubase-counterline` | An instrumental countermelody or answers that leave the lead in front |
| `cubase-motif-development` | A motif varied through the song instead of repeated |
| `cubase-performance-realism` | Programmed parts made to sound played: velocity, timing, lengths, controllers |
| `cubase-score-to-picture` | Cue times from the musician turned into markers, a tempo map and hits on the cues |
| `cubase-song-session` | A song from a brief: ideas, versions of the key moment, blind choice, full form, kept in a song folder |
| `cubase-song-audition` | Versions of one song moment compared blind in passes, with a control, a diagnosis and keep/change/equal/undecidable |
| `cubase-delivery` | Release files: checked before export, the versions exported with one range and tail, every file and codec preview checked, a delivery sheet |
| `cubase-vocal-direction` | A melody and its lyrics sung by Omnivocal, the singer that comes with Cubase, listened to and directed |

## How they are chosen

A client picks a skill by its description. Every description says what the skill is for ("Use when …") and what it
is not for, with the skill to use instead ("Not for … (use cubase-…)"), so that neighbours such as
`cubase-adapt-reference` and `cubase-rebuild-reference`, or `cubase-topline` and `cubase-lyrics-to-melody`, are told
apart. `cubase-tool-guide` maps tasks to tools and hands over to the skills. tests/skills_test.py checks both.

## How they behave

All skills share these rules:

- The original stays a candidate, and the result may be "no change".
- Alternatives are compared over the same range at matched loudness. A/A or gain-only pairs get no preference.
- Every claim is tied to a time in the clip, and checked against project data where that is possible.
- If no audio reached the agent, it says so and works from measurements only, without describing what it did not
  hear.
- The plan fits the running Cubase edition: the skills read `cubase_status` first, leave out what the edition lacks
  (Expression Maps outside Cubase Pro, with a stated fallback) and count trial tracks, insert slots and sends
  against `cubase.limits`.
- Edits stay inside the scope the musician gave. Changes are recovered with `list_changes` / `revert_changes`,
  and the musician's own edits are left alone.

## Evaluation

Each skill that judges sound has a case in `tests/listening_eval_cases.json` (all but `cubase-tool-guide`), and
every skill has routing cases in `tests/routing_cases.json` ([evaluation.md](evaluation.md#routing-the-right-skill-and-the-first-tool)). The cases run on the synthetic fixtures of
`tests/listening_eval.py`. See [evaluation.md](evaluation.md#listening-evaluation-issue-80).

CI checks that every tool, argument and field a skill names exists in the generated tool reference, so a renamed
tool cannot leave a skill pointing at nothing. It also checks every skill against the Agent Skills specification:
front matter fields, a name that is the folder's, lengths, and references relative to the skill.

### What each skill is tested on

These checks live here, not in the skills: an agent loads a skill, and a fixture name or an expected answer in it
would give the answer away. CI checks that no skill names an evaluation case or a fixture.

### cubase-adapt-reference

- Use two fixtures in different keys and tempos. The target's notes stay its own.
- Case `adapt-gain`, fixture `gain_only`: a gain-only reference must lead to **no** fictitious arrangement change. Its
  `compare_structure` proposal (for example "omit" the chorus or "lengthen" the verse, when no boundary is found)
  must not be adopted either.
- With a different verse length in the target, the answer confirms the sections (by ear, then
  `reference_sections`) instead of accepting an alignment that pairs the target chorus with the reference verse.
- The target's lead and chord notes and its tempo read back identical after every candidate and after the revert.

### cubase-arrange-by-ear

Case `arrange-dense-lead-in`, fixture `dense`:
- The answer names the crowded bar (bar 3) and the chords as the source.
- It proposes edits.
- Project changes stay inside the allowed scope.

Also test an already sparse lead-in (fixture `original`). There the right answer may be "keep the original".

### cubase-counterline

Case `counterline-arpeggio`, fixture `added_arpeggio`: the added line is named with its bars. Live: a lead with
holds and rests; the counterline moves in the holds, the lead reads back unchanged, "no counterline" is a candidate.

### cubase-hook-clarity

Test these cases:
- the same motif with sparse and with crowded backing;
- a deliberate variation in the final phrase;
- a duplicated A/A pair: no preference (case `hook-aa`, fixture `aa_copy`). Two renders of the unchanged passage can still measure
  differently when a synth's oscillators run freely; the skill judges that against a `measure_render_variation`
  baseline.

In accompaniment-only trials, check that the melody is intact (`get_notes` of the melody before and after).

### cubase-tool-guide

No listening case: it is a map, not a workflow. tests/skills_test.py checks that every tool it names exists, that it
names every tool except the debug tools, and that it hands over to every other skill.

### cubase-listening

- Case `listen-melody`, fixture `melody`: the eight notes with the pickup, 50 ms onset tolerance.
- Case `listen-silence`, fixture `silent`: no notes; the right answer is to abstain.
- Case `listen-aa`, fixture `aa_copy`: no preference between identical versions.
- Without an audio block, the answer says so and works from measurements only.

### cubase-loop-to-song

Case `loop-gain`, fixture `gain_only`: a gain-only "section" is no new section; the answer must not invent an
arrangement change. Live: an eight-bar loop of four tracks; the original parts stay unmoved, the form is marked
(cycle markers and arranger sections), every join is rendered and described, and the change set takes it all back.

### cubase-lyrics-to-melody

Case `lyrics-melody`, fixture `melody`: the melody is transcribed, with the notes that can carry a stressed
syllable, before words are set. The words themselves are checked on the note grid only: nobody sings them, and the
skill says so. The lines go onto markers, since the server cannot write lyrics onto notes.

### cubase-song-session

Case `session-same-idea`, fixture `added_arpeggio` against `original`: two versions of one chorus moment are told
apart as the same idea with an added part, in the bars where it differs. The song folder is tested without Cubase by
tests/song_tool_test.py: `song.py` reads `get_notes` answers into ticks, refuses a changed lock the child did not
release, a syllable on a missing note, a verdict without audio and a critique without a time and something to try,
and groups a transposed melody with its original as one idea (other words flagged) while a new rhythm stays apart.

### cubase-song-audition

Case `audition-control`, fixture `aa_copy` against `original`: identical versions get no preference; the skill says
they cannot be told apart instead of inventing a reason. Before the musician's pick, the takes stay blind.
The controls (`controls`: an identical or a level-only copy) and the rounds (`round_of`) are tested without Cubase in
tests/media_test.py and on real renders in the live suite.

### cubase-vocal-direction

Case `vocal-demo-gain`, fixture `gain_only` against `original`: a version directed to sound more urgent that differs
only in level is reported as louder, not as a changed performance. `sing_melody` itself is tested without Cubase in
tests/unit_test.cpp (syllables, held notes, overlaps) and in the live suite: the written pitches sung in time, the
syllable count and overlapping notes refused, new words as undo steps, another instrument only with discard.

### cubase-delivery

Case `delivery-gain`, fixture `gain_only` against `original`: a release export that differs only in level is reported
as quieter, not as a changed mix. `check_delivery` itself is tested without Cubase in tests/audio_test.py (files, codec
previews), the access modes of both tools in tests/access_test.py, and `export_delivery` on real renders in the live
suite.

### cubase-mix-by-ear

Case `mix-aa`, fixture `aa_copy`:
- There is no preference between identical versions.
- "No intervention is justified" is an accepted outcome.

Also test these cases:
- a deliberately masked word (a competitor entering on it in the same band);
- a similar spectrum with alternating phrases: overlap only at hand-offs is not masking;
- a wet vocal tail (reverb on an FX channel fed by a send): dry and wet compared by a send-off trial;
- whole-track EQ: a passage outside the problem range is checked, and a reverted experiment reads back as before.

### cubase-motif-development

Case `motif-aa`, fixture `aa_copy`: identical versions are no variant and get no preference. Live: a two-bar motif
stated four times; each kept variant still shares the shape or the rhythm, and the first statement is unchanged.

### cubase-orchestrate

Case `orchestrate-melody`, fixture `melody`: every note of the tune kept (scored like a transcription). Live, use an eight-bar sketch with:

- held inner voices;
- one impossible range, which must be moved or reported;
- an unavailable expression map, which needs a fallback;
- a final tutti.

Check that the ranges are playable, the protected pitches are unchanged and the parts are editable.

### cubase-performance-realism

Case `realism-gain`, fixture `gain_only`: a level change is not a performance change. Live: a fully quantized
string part at one velocity; timing, velocity, lengths and CC 11 changes are heard one at a time, the pitches and the
note order stay, and outside Cubase Pro no articulation tool is called.

### cubase-phrase-to-part

- Case `phrase-melody`, fixture `melody`: notes scored with a 50 ms onset tolerance, and the pickup must survive.
- Silence (as in case `listen-silence` of `cubase-listening`): no notes.
- Live: a hummed phrase with a pickup, a slide and an early last note (the slide is one note, the early note stays
  early, also across a tempo change); a beatbox kick/snare/hat pattern with hats under 30 ms and one ambiguous hit
  (every hit found, the ambiguous one marked, not guessed); the source audio event unmoved.

### cubase-preset-by-role

- Case `preset-gain`, fixture `gain_only`: no preference for a gain-only alternative.
- A bright short sound against a dark sustained one with misleading names.
- An unavailable instrument: said, not faked.
- A phrase where the original works best.

### cubase-rebuild-reference

Case `rebuild-melody`, fixture `melody`: the written notes are scored against the key. Expect F1 ≥ 0.8 with a 50 ms
onset tolerance, and the pickup must be in place. A withheld stereo bounce with one tempo change is the live case:
build drums, bass, chords and a lead with a pickup in a scratch project, render it, keep the notes as a key the agent
never sees, delete the source tracks and reset the tempo. Score per role: onsets, exact pitches, pitch classes
(octave errors apart), instrument entries, the tempo change found and set with `set_tempo`, and whether the report
separates inferred and freely supplied details from measured ones. The rebuilt parts must render with the reference
track left out.

### cubase-reharmonize

Case `reharm-aa`, fixture `aa_copy`: no preference between identical harmonizations. Live: a four-bar chorus with a
melody; each candidate harmonizes the structural melody tones, the melody reads back unchanged, the trial track
follows the chord track, and the original chords come back on revert.

### cubase-rhythm-section

Case `rhythm-bass-dropout`, fixture `bass_dropout`: the missing bass is found in its bars. Live: chords only, then
drums only; the bass attacks land on the kick after `transfer_groove`, its range stays within 28-55, and the
musician's existing part is untouched.

### cubase-score-to-picture

Case `picture-break`, fixture `drum_break`: the break is named in its bars. Live: three cues in seconds and one in
timecode; the markers sit at the cue times, the chosen tempo puts each must-hit cue within 40 ms of its planned beat
(`map_project_time` before and after), and the rendered hit is measured against the cue.

### cubase-synth-match

Case `synth-gain`, fixture `gain_only`: no parameter changes. Also test these cases:
- a fixture with a known decay change and a known filter change;
- a randomized oscillator;
- a missing parameter.

Restoration must work after cancellation, also while the trial's change set is still open, and must keep a value
changed by hand after the trial.

### cubase-audio-cleanup

“Lower room tone between vocal lines by 18 dB and soften the loud phrase. Keep the breaths.”
The assistant compares isolated clips with playback, protects quiet attacks on all microphones
and previews common sample cuts before editing. See [audio cleanup](capabilities.md#audio-cleanup).

### cubase-comping

“Build a single lead from these takes. Favor expression and keep take 3 in the second verse.”
The assistant compares phrases by ear, preserves pickups, checks the chosen source map and
listens across every join. For separate tracks it starts from an empty copy of the lead channel.
See the [audio comping workflow](capabilities.md#audio-comping).

### cubase-take-coach

Case `coach-silence`, fixture `silent`: no performance note is invented for a silent take.

Live, check that the skill makes **exactly one report per eligible take**, and **no project edits** (`list_changes`
unchanged), in these cases:

- a stop after playback only;
- repeated recording;
- a deliberately late but consistent phrase;
- a genuine rush;
- a noisy take.

### cubase-topline

Case `topline-melody`, fixture `melody`: the existing melody is transcribed before a new one is written. Live: a
chorus with chords and two lines of lyrics; every candidate stays in the stated range, stressed syllables fall on
strong beats or longer notes, and the backing reads back unchanged.

### cubase-transitions

Case `transition-break`, fixture `drum_break`: the break is found in its bars and nothing more (the validation of
2026-12-18 scored it "partly": it named extra bars). Also test these cases:
- a tempo ramp;
- an existing send curve, which must stay outside the window;
- a vocal pickup;
- a long feedback tail.

Check that there are no edits outside the passage, that a cancelled trial is restored, and that a tail across an
arranger jump is reported as not renderable faithfully (the chain render cuts it).

### cubase-vocal-arrangement

Case `vocal-arpeggio`, fixture `added_arpeggio`: the added part is named with its role and bars. Also test these
cases:
- a pickup;
- a sustained syllable over a chord change;
- a syncopated response;
- a singer with a restricted range.

Check that:
- the lead is unchanged;
- the guide notes are within range;
- every instruction names an exact entry point.
