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
