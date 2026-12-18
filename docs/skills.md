# Agent skills for listening workflows

`.agents/skills/` holds skills in the [Agent Skills](https://agentskills.io/specification) format: each is a folder
with a `SKILL.md` (name, description, compatibility) and, for `cubase-listening`, a `scripts/` helper. Nothing in
them is written for one client: any agent that loads Agent Skills and calls MCP tools can use them, and every client
is assumed to receive audio the same way. A skill decides what to
listen for, how to read what it hears, and which alternative to try. cubase-mcp itself only provides project
state, renders, previews, auditions, edits and recovery. No model, credentials or music-analysis dependencies
run inside Cubase.

## Installing

Put the skill folders you want wherever your agent client loads Agent Skills from; the standard leaves that place
to the client. Start with
`cubase-listening`: the other skills rely on its rules. Its helper `scripts/listen.py` needs only Python 3, with
nothing else to install. Its smoke test is in its `SKILL.md`.

## The skills

| Skill | For |
| --- | --- |
| `cubase-listening` | The base: how to render, hear, measure and record evidence, and what to say when no audio arrives |
| `cubase-arrange-by-ear` | An entrance that should land harder by arrangement, not by level |
| `cubase-rebuild-reference` | A passage of a recording rebuilt as separate editable parts |
| `cubase-phrase-to-part` | A hummed, sung or beatboxed idea turned into a MIDI part |
| `cubase-mix-by-ear` | A masked word or a muddy passage: cause found, smallest change tried |
| `cubase-preset-by-role` | A preset chosen by how it plays under the vocal or in its role |
| `cubase-take-coach` | One performance note per recorded take; observes only |
| `cubase-orchestrate` | A piano sketch arranged for strings, winds and brass |
| `cubase-adapt-reference` | A reference's production decision applied with the song's own material |
| `cubase-vocal-arrangement` | Doubles, harmonies and answers around a lead, with cues and guide MIDI |
| `cubase-synth-match` | A synth sound moved toward a reference through reversible parameter trials |
| `cubase-hook-clarity` | Whether a weak hook is caused by the tune or by the accompaniment |
| `cubase-transitions` | Fills, breaks and effect throws into a section |

## How they behave

All skills share these rules:

- The original stays a candidate, and the result may be "no change".
- Alternatives are compared over the same range at matched loudness. A/A or gain-only pairs get no preference.
- Every claim is tied to a time in the clip, and checked against project data where that is possible.
- If no audio reached the agent, it says so and works from measurements only, without describing what it did not
  hear.
- Edits stay inside the scope the musician gave. Changes are recovered with `list_changes` / `revert_changes`,
  and the musician's own edits are left alone.

## Evaluation

Each skill has a case in `tests/listening_eval_cases.json`. The cases run on the synthetic fixtures of
`tests/listening_eval.py`. See [evaluation.md](evaluation.md#listening-evaluation-issue-80).

CI checks that every tool, argument and field a skill names exists in the generated tool reference, so a renamed
tool cannot leave a skill pointing at nothing. It also checks every skill against the Agent Skills specification:
front matter fields, a name that is the folder's, lengths, and references relative to the skill.

### What each skill is tested on

These checks live here, not in the skills: an agent loads a skill, and a fixture name or an expected answer in it
would give the answer away. CI checks that no skill names an evaluation case or a fixture.

### cubase-adapt-reference

- Use two fixtures in different keys and tempos. The target's notes stay its own.
- A gain-only reference must lead to **no** fictitious arrangement change (fixture `gain_only`).

### cubase-arrange-by-ear

Case `arrange-dense-lead-in`, fixture `dense`:
- The answer names the crowded bar (bar 3) and the chords as the source.
- It proposes edits.
- Project changes stay inside the allowed scope.

Also test an already sparse lead-in (fixture `original`). There the right answer may be "keep the original".

### cubase-hook-clarity

Test these cases:
- the same motif with sparse and with crowded backing;
- a deliberate variation in the final phrase;
- a duplicated A/A pair: no preference (case `listen-aa`).

In accompaniment-only trials, check that the melody is intact.

### cubase-mix-by-ear

Case `mix-aa`, fixture `aa_copy`:
- There is no preference between identical versions.
- "No intervention is justified" is an accepted outcome.

### cubase-orchestrate

Use an eight-bar sketch with:

- held inner voices;
- one impossible range, which must be moved or reported;
- an unavailable expression map, which needs a fallback;
- a final tutti.

Check that the ranges are playable, the protected pitches are unchanged and the parts are editable.

### cubase-phrase-to-part

- Case `phrase-melody`, fixture `melody`: notes scored with a 50 ms onset tolerance, and the pickup must survive.
- Case `listen-silence`: no notes.

### cubase-preset-by-role

- A bright short sound against a dark sustained one with misleading names.
- A gain-only alternative: no preference.
- An unavailable instrument: said, not faked.
- A phrase where the original works best.

### cubase-rebuild-reference

Case `rebuild-melody`, fixture `melody`: the written notes are scored against the key. Expect F1 ≥ 0.8 with a 50 ms
onset tolerance, and the pickup must be in place. A withheld stereo bounce with one tempo change is the live case.

### cubase-synth-match

Test these cases:
- a fixture with a known decay change and a known filter change;
- a gain-only difference, where no parameter should change;
- a randomized oscillator;
- a missing parameter.

Restoration must work after cancellation.

### cubase-take-coach

Check that the skill makes **exactly one report per eligible take**, and **no project edits** (`list_changes`
unchanged), in these cases:

- a stop after playback only;
- repeated recording;
- a deliberately late but consistent phrase;
- a genuine rush;
- a noisy take.

### cubase-transitions

Test these cases:
- a tempo ramp;
- an existing send curve, which must stay outside the window;
- a vocal pickup;
- a long feedback tail.

Check that there are no edits outside the passage, and that a cancelled trial is restored.

### cubase-vocal-arrangement

Test these cases:
- a pickup;
- a sustained syllable over a chord change;
- a syncopated response;
- a singer with a restricted range.

Check that:
- the lead is unchanged;
- the guide notes are within range;
- every instruction names an exact entry point.
