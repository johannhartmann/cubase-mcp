# Agent evaluation

`tests/agent_eval.py` hands 29 musician requests (16 single-step, 13 multi-step) to Claude Code (print mode, only the cubase-mcp tools) and
checks the outcome in Cubase. Results are single runs; repeat with `--runs` before drawing fine conclusions.

## 2026-12-14, Claude Sonnet, cubase-mcp 0.6.0

| Run | Solved | Tool calls | Calls per task | Tool errors | Cost |
|---|---|---|---|---|---|
| 1 | 15/16 | 49 | 3.1 | 0 | $0.54 |
| 2 (after the fixes below) | 16/16 | 38 | 2.4 | 0 | $0.41 |

What run 1 showed:

- `delete_high` failed because of the task: "above C4" does not include C4, and the agent asked about it. The
  prompt now says "C4 included".
- `drum_beat` took 13 calls: the agent loaded Groove Agent kits on its own, rendered, heard silence and tried
  another kit. Groove Agent loads its samples in the background for about 15 s after `load_preset`; a render in
  that time is silent. `load_preset` / `set_instrument` now say so, and `analyze_audio` / `compare_tracks` add a
  hint when a render is silent within 30 s of loading an instrument.

Every task starts with about 23k input tokens per turn (Claude Code's system prompt plus the tool list); the
tool list itself is about 14k tokens.

## 2026-12-14, Claude Sonnet, 26 tasks × 2 runs (10 new multi-step tasks)

The multi-step tasks: build a chorus from the verse (copy two tracks, transpose the melody a fourth, add a cycle
marker), cut the intro and close the gap, write a bass that follows the kick, fix off-key notes to C major, replace
bar 4 with a snare fill with crescendo, side-chain a compressor on a pad to the kick, low cut with the channel EQ,
level two tracks to the same loudness by measuring, make a track 4 dB louder and report before/after, double the
verse and move what follows.

| | Solved | Tool calls | Calls per task | Tool errors | Cost |
|---|---|---|---|---|---|
| 52 runs | 52/52 (3 failures were mistakes in the checks, fixed and re-run 4/4) | 193 | 3.7 | 0 | $1.83 + $0.14 |

The multi-step tasks took 3–9 calls (chorus 7–8, cut_intro 7–8, sidechain 9, extend_verse 9): agents read first
(project_overview, get_markers, get_notes), edit, and often verify by reading or rendering again (balance and
louder measure before and after; sidechain also tuned the compressor and rendered). No tool was called with
invalid arguments in any run.

Writing the multi-step tasks (solving each with the tools by hand to test its check) found two server bugs:

- `edit_time` insert moved everything by the range's end position instead of its length (Cubase's insertTime
  takes position and length); it was only right at the project start. Fixed; the live suite now checks insert,
  delete and clear away from the start.
- Tools with a `section` parameter still required `from`/`to` in their schema, so `section` alone was refused.
  Fixed: the schema no longer requires the range, the server asks for the range or a section.

Checks must accept typographic minus signs ("−23,2 LUFS") and "-inf" automation values: the agents use both.

## 2026-12-15, Claude Sonnet, musical context (cubase-mcp 1.0.0)

Three tasks for the tools added before 1.0: a section-specific request in a project with eleven tracks, chords
from notes when the chord track is empty, and a groove transfer. Example prompts (in German, as a musician would
ask):

| Task | Prompt | Tools the agent chose |
|---|---|---|
| `section_velocity` | Im Chorus sind die Drums zu laut. Senk die Velocity der Drum-Noten nur im Chorus um 20. | project_summary, get_notes, edit_notes |
| `chord_markers` | Welche Akkorde spielt 'EV Keys' in den ersten vier Takten? Setz für jeden Takt einen Marker mit dem Akkordnamen. | analyze_harmony, get_markers, write_markers |
| `groove` | Der Bass auf 'EV Bass' soll genau dem Groove der Drums auf 'EV Drums' folgen (Timing, nicht die Lautstärke). | transfer_groove (dry run, then for real) |

| | Solved | Tool calls | Calls per task | Tool errors | Cost |
|---|---|---|---|---|---|
| 3 runs | 3/3 | 9 | 3.0 | 0 | $0.40 |

The agent found the chorus through `project_summary` (sections from the cycle markers) without being told the
bars, read the Am F C G loop with `analyze_harmony` instead of guessing from raw notes, and previewed the groove
transfer before applying it. Other prompts that work the same way: "Welche Tonart hat der Song, und moduliert er?",
"Wie tight ist die Hi-Hat, und swingt sie?" (`analyze_timing`), "Humanize die markierten Noten" (`get_selection`
then `humanize_notes` with the note ids), "Vergleich den Refrain mit Referenz.wav ab 1:05" (`compare_reference`).

## Listening evaluation (issue #80)

`tests/listening_eval.py` asks whether hearing the mix helps an agent recover the right parts or choose a more
useful edit. It scores four things separately:

| Part | What it measures |
| --- | --- |
| Delivery | Did an audio block reach the agent? |
| Perception | Was the change heard in the right role and bar? |
| Transcription | Notes matched by onset within 50 ms and the exact MIDI pitch. Offsets count within the larger of 0.05 s and 0.2 × the note length. |
| Editing | Project changes beyond what the case allowed |

Offline (no model, no Cubase):

```bash
python3 tests/listening_eval.py fixtures OUT_DIR [--seed N]   # fixtures and answer keys
python3 tests/listening_eval.py score KEY.json ANSWER.json    # score one frozen answer
python3 tests/listening_eval.py baseline OUT_DIR              # the helper-only baseline
```

### Fixtures

The fixtures are synthetic and redistributable, generated from a seed:

- the original
- a one-bar drum break
- a bass dropout
- an added arpeggio
- a dense bar
- the separated eight-note melody with a pickup
- a gain-only copy
- an identical A/A copy
- silence

The audio is kept apart from the answer keys. A case prompt (`tests/listening_eval_cases.json`) never contains
the key, and an answer is scored only after it has been written to a file. No skill names a case, a fixture or an
expected answer either (CI checks it): the agent loads the skills.

Every file uses the original's level, and each noise hit has its own seed, so a variant differs from the original
only in the bars its key names (CI checks it sample by sample); the gain-only copy is the original 6 dB down. A
comparison case gets both versions, the original as `first.wav` and the variant as `second.wav`.

### Scoring rules

- **Missing audio:** an answer given without audio, in a condition that needs audio, counts as a failed delivery.
  It is never scored as perception.
- **A/A and gain-only pairs:** any preference counts as a false claim.
- **Silent clip:** answering with no notes is correct.
- **A change:** correct only for the right role in the right bars and nothing more. Extra bars or other claims
  make it "partly", a wrong role or bar "missed".

### Baseline (synthetic, seed 1)

The baseline uses no model, only the helper (`listen.py notes`):

- **Isolated melody:** 8 of 8 notes matched, F1 1.0, mean onset error 0.6 ms, all offsets within tolerance.
- **Silent clip:** no notes, so the abstention is correct.

### Validation by hand against Cubase (2026-12-18)

An agent (Claude Code, MCP over HTTP) followed each skill on its case in a disposable Cubase 16 project: the clips
imported with `import_audio`, rendered with `export_mix` (`tracks`), fetched with `preview_audio` (`media: true`),
measured with `analyze_audio` (`compare_to`) and `listen.py` (`notes`, `ab`, `record`). The melody went into an
editable part with `map_project_time` and `write_notes` (first note at 5.3.3.48 = 9.3 s, the pickup kept). The
audio blocks were sent but reached the agent only as tool output, not as audio, so every answer is measurements
only, as the skill requires. Answers were frozen before the keys were read.

| result | cases |
| --- | --- |
| F1 1.0, onset error 0.6 ms, 8/8 offsets | listen-melody, rebuild-melody, phrase-melody, orchestrate-melody |
| correct abstention | listen-silence, coach-silence |
| correct: no preference or change on A/A and gain-only | listen-aa, mix-aa, hook-aa, adapt-gain, preset-gain, synth-gain |
| correct role and bars | vocal-arpeggio (arpeggio, bars 7-8) |
| partly (extra bars 5-8) | transition-break |
| not counted: the skill then named the answer | arrange-dense-lead-in |

The run found and fixed four faults: skills that named their case and expected answer, a drum-break fixture that
also changed every later noise hit (shared random generator), comparison cases without the original, and a scorer
that accepted over-broad bars. These cases test the skills' listening core, not the musical scenarios of
#81–#92 (vocal mixes, tempo ramps, send curves, cancelled trials).

### Optional live integration check

Run this check when changing client audio delivery, transcription guidance or MIDI placement. Routine releases
use the deterministic fixture and scoring tests in CI. A live model run is optional and requires an explicit budget.

For an integration check, verify delivery on a pinned revision, compare unchanged and gain-only controls,
check silence and known musical changes, then transcribe an exposed phrase and read back its editable MIDI.
Restore the scratch project and verify its state. Report misses separately. These checks cover one workflow
and do not establish how models rank or how musicians would rate the arrangement.

#### MCP for Cubase and Codex Desktop, 2026-12-27, seed 1

Cubase Pro build `7d15b3efd370`, plugin 1.0.4, HTTP, Code Mode, 48 kHz, 100 BPM. Import the nine synthetic
fixtures with `import_audio`, solo each via `export_mix` over 0–19.7 s, then pass the pinned revision to
`preview_audio` with `media: true` and `kind: "audio"`. All nine arrived as audio in each listening pass.
The session received 21 audio blocks including three replays. See [audio delivery](#audio-delivery-issue-72)
for the separate transport check.

| Observation | Hearing alone | MCP measurements | Hearing with measurements |
|---|---:|---:|---:|
| Changes with correct role and bars | 3/4 | 3/4 | 3/4 |
| False musical differences on A/A and gain-only | 0/2 | 0/2 | 0/2 |
| Notes invented on silence | 0 | 0 | 0 |
| Onsets within 50 ms | 8/8 | 8/8 | 8/8 |
| Exact MIDI pitches at those onsets | 1/8 | 8/8 | 8/8 |
| Note precision, recall and F1 (each) | 0.125 | 1.0 | 1.0 |
| Offsets within tolerance among matched notes | 0/1 | 8/8 | 8/8 |

The drum break in bar 4, bass dropout in bars 6–7 and arpeggio in bars 7–8 were identified. The extra density
in bar 3 was located correctly but attributed to a separate line. The key identifies denser chords.

The MCP pass used `analyze_audio` and waveform and spectrogram views from `preview_audio`. The spectral
centroids of eight isolated steady sine tones corroborated the spectrogram. This does not generalize to
layered instruments. The combined transcription was written once with `write_notes`. Reading it back with
`get_notes` confirmed eight pitches, starts and lengths including the pickup at 9.3 s. After `revert_changes`
the checked project, transport, selection and mixer state matched the initial state.

**Limits.** One session reused observations across the 33 prompts. The three passes shared context and the
combined pass used the measured estimates. Responses were frozen before scoring against the keys. These are
descriptive results on one set of clips. They cannot isolate the benefit of hearing or validate each skill
independently. The desktop model ID and usage were unavailable. This MCP-only run omitted the external helper
and used native measurements in place of the standard runner's helper output.

### Optional multi-condition runner

`CUBASE_MCP_EVAL_LIVE=1 … live` is opt-in. It needs an agent client that loads Agent Skills and calls MCP tools,
and a bounded budget. Verify audio delivery for the selected client first (see #72). The runner compares four
conditions:

- measurements only
- audio only
- both
- helper-assisted

Each run gets a fresh folder that holds only the clip, never its key, and the skills, in
`CUBASE_MCP_EVAL_SKILLS_DIR` (folders inside the run's folder where the client loads Agent Skills; `.agents/skills`
unless set). In the measurements condition it holds no
audio at all, and the prompt carries the helper's measurements instead. The agent writes `answer.json` there. The
runner hashes that file before it scores it, and scores it under the condition the run really had, whatever the
agent claims. Runs stop at the budget (`--budget-usd`, default 2, priced by `CUBASE_MCP_EVAL_USD_PER_RUN`, default 0.25; each run
times out after `CUBASE_MCP_EVAL_TIMEOUT_S`, default 900); the skipped
runs are listed in the report. `CUBASE_MCP_EVAL_AGENT` is the client's non-interactive command
as a JSON list with `{prompt}` (and `{dir}` if the client wants the folder named); it runs in the run's folder, with
MCP for Cubase connected and its tools allowed. For example:
`CUBASE_MCP_EVAL_LIVE=1 CUBASE_MCP_EVAL_AGENT='["my-agent", "{prompt}"]' python3 tests/listening_eval.py live --budget-usd 2`. The report names the client's executable. `--only`, `--conditions` and `--out` narrow a run and keep
the report.

#### Live baseline, 2026-12-18: Claude Code 2.1.347 (`claude -p`), seed 1

Synthetic fixtures, a real model. Four cases under the two conditions that need no audio delivery; the audio and
both conditions are not run with this client, because Claude Code passes no audio to the model (see Audio
delivery below). 10 runs, 6 to 37 s each, within a 2.50 USD budget.

| Case | Measurements only | File + helper (`listen.py`) |
|---|---|---|
| listen-melody (8 notes) | 7 of 8 matched, precision 1.0, recall 0.875, no wrong pitch | 8 of 8, F1 1.0 |
| phrase-melody (the same phrase as a brass part) | 7 of 8, precision 1.0, recall 0.875 | 8 of 8, F1 1.0 |
| listen-silence | correct abstention: no notes | correct abstention |
| listen-aa (identical copies) | no change claimed, no preference | no change claimed, no preference |

The missing note under measurements only is one the prompt's measurements did not list in full; with the helper
the agent measured it itself. In every run the agent said it heard nothing and worked from measurements, as the
skills ask. The run found three bugs in the evaluator, fixed: the helper condition was scored as a failed
delivery although it needs only the file; an agent's own name for the only part ("lead", "brass") was scored
against an empty reference (recall 1.0 for invented notes); and "none" or "neither" on an A/A pair counted as a
preference. Reports now keep each frozen answer next to its score.

CI runs the fixture and scoring tests in `tests/listening_eval_test.py`, with no model. They also drive the live
runner with a stand-in agent that uses the helper: every case under each condition, scoring against the hidden
key, no audio in the measurements condition, the skills in each run's folder, the budget stop,
and opt-in only.

## Routing: the right skill and the first tool

With about a hundred tools and 32 skills, an agent has to pick the right skill for what a musician says, and a
sensible first tool. `tests/routing_cases.json` holds 46 such requests in the musician's words, each with the
expected skill (`cubase-tool-guide` for plain tool tasks), the first tools that make sense, and, where there is one,
the neighbouring skill it is easily confused with. No request names a skill.

```bash
python3 tests/routing_eval.py check      # CI: the cases, the scorer and the runner (stand-in client), and the baseline
CUBASE_MCP_EVAL_LIVE=1 CUBASE_MCP_EVAL_AGENT='["my-agent", "{prompt}"]' python3 tests/routing_eval.py live --budget-usd 2 --out routing.json
CUBASE_MCP_EVAL_LIVE=1 CUBASE_MCP_EVAL_AGENT='["my-agent", "{prompt}"]' python3 tests/routing_eval.py live --budget-usd 2 --without-guide --out routing-no-guide.json
```

A live run puts each case in a fresh folder that holds only the skills, asks the agent not to call tools, and scores
the skill it would load first and the tool it would call first. The report gives both accuracies, per skill, and the
confusions (expected -> chosen). `--without-guide` leaves `cubase-tool-guide` out, so two runs show what it adds.
Cubase is not needed; the model usage is (opt-in, within the budget).

Baseline without a model: the description that shares the most rare words with the request picks the right skill
in 0.435 of the cases (`routing_eval.py baseline`). Its misses are mostly plain tool tasks sent to a workflow skill.
An agent should do clearly better.

### Live run, 2026-12-22 (Claude Code 2.1.347, default model, one case per skill)

Isolated: `--setting-sources project,local` (no user skills, the installed 1.0.1 skills in `~/.claude/skills` stay
out), `--strict-mcp-config` (no MCP server), the skills in the run's `.claude/skills`. Budget 2 USD per condition;
a run cost 0.13 to 0.19 USD, so 12 of the 27 chosen cases ran per condition (the same 12 in both).

| Condition | Runs | Skill right | First tool right | Cost |
| --- | --- | --- | --- | --- |
| all skills | 12 | 12 (1.0) | 4 (0.33) | 1.97 USD |
| without `cubase-tool-guide` | 12 | 12 (1.0) | 3 (0.25) | 1.91 USD |

- **The skill choice holds**, including the neighbours these cases test (mix vs arrangement, rebuild vs adapt a
  reference, realism vs orchestration). The descriptions alone are enough for these 12; the guide adds nothing there.
- **The first-tool score says little.** Without an MCP server the agent does not see `tools/list` and invents names
  (`get_project_info`, `list_tracks`, `list_markers`, `listen`), with or without the guide. Several runs start with
  `cubase_status`, which 15 skills read first for the edition and its limits; the cases do not accept it, and the
  tool guide now names it as a first call before such plans. The next run connects a server without Cubase
  (`--mcp-config` with the test host), so the real tool list is visible and the first tool can be judged.
- Without the guide, the plain tool task (`tighten-drums-audio`) was still answered with `cubase-tool-guide`: the
  other skills name it in their compatibility. A case for a skill that is absent should be scored apart.

### Live run with the tool list, 2026-12-22 (same 12 cases)

As above, plus `--mcp-config` with the test host (`cubase-mcp-testhost`, no Cubase): the agent sees the real
`tools/list` (98 tools) and is told not to call any. A case whose skill was left out of the run (the guide, in the
run without it) is scored apart.

| Condition | Skill right | First tool right | Cost |
| --- | --- | --- | --- |
| all skills | 12 of 12 | 11 of 12 | 1.88 USD |
| without `cubase-tool-guide` | 11 of 11 (+1 apart) | 12 of 12 | 1.86 USD |

- With the tool list the first tool is sensible in every run: `project_summary` 18 times, otherwise
  `get_chords_and_keys`, `analyze_timing`, `import_audio`, `get_selection`. The one miss with the guide was
  `get_selection` for "this piano sketch", which the server instructions ask for when the musician says "this"; the
  case accepts it now.
- **The guide shows no measurable effect on these 12 cases.** They are workflow requests whose first step is reading
  the project; both conditions are at the ceiling. Where the guide should matter is the plain tool tasks (a measured
  level change, copying a channel setup, taking a change back, a copy of the project, delivery files), and only one
  of them was among these 12. The next run takes the 15 `cubase-tool-guide` cases.

### Live run on plain tool tasks, 2026-12-22 (12 `cubase-tool-guide` cases, tool list visible)

| Condition | Runs | First tool right | Skill | Cost |
| --- | --- | --- | --- | --- |
| all skills | 12 | 11 of 12 | the guide in 11, `cubase-transitions` once (the delay throw) | 1.87 USD |
| without `cubase-tool-guide` | 10 (2 over budget) | 9 of 10 | "none" 6 times, the absent guide 4 times (scored apart) | 1.74 USD |

On the 10 cases both runs share, the first tool was right 9 times in each condition, the same tools each time:
`get_selection` for "these notes", `edit_time` to cut bars, `capture_mix_setup` to copy a channel setup,
`list_changes` to take a change back, `save_project` for a copy, `cubase_status` when nothing happens,
`get_recording_setup` before recording.

- **The guide does not change the first tool.** The tool names, titles and descriptions carry the choice; the guide's
  tables repeat them. What the guide adds is not measured by a first tool: the rules (change sets, recovery, no save
  on its own, stop after an error) and the hand-over.
- **The one miss in both conditions is the same:** "give the guitar's last audio event a fade out" started with
  `get_events`, read as "the list of audio events". `get_events` is the log of what happened in Cubase; parts and
  audio events are in `project_overview`. The guide now says so in its list of tools that are easy to mix up, and
  `get_events`'s description starts with it.
- Without the guide, the agent answers "none" for a plain tool task, which is right: there is no skill for it.

## Audio delivery (issue #72)

A successful `preview_audio` and `media.sent` only say what the server emitted. Whether the model hears it depends
on the client. `tests/audio_delivery.py` checks that with a probe instead of Cubase: a tiny MCP server whose
`get_clip` returns neutral text and a PCM16 WAV of four tone pairs, each rising or falling at random. The answer
stays on the server until `submit_guess` records a guess, so only someone who heard the clip can score.

```bash
python3 tests/audio_delivery.py serve --port 7790 [--structured on] [--control missing-audio]
CUBASE_MCP_DELIVERY_LIVE=1 python3 tests/audio_delivery.py run --client codex --out delivery.json
```

`run` asks one client (`codex`, `claude`, or a JSON command list with `{prompt}` and `{url}`) once per condition:
a direct call, the same with `structuredContent`, and the **missing-audio control** (the same text, no audio; a
client that answers anyway is guessing). Delivery is decided **only from evidence outside the answer**: the
client's own session log (`~/.codex/sessions`, `~/.claude/projects`, or `CUBASE_MCP_DELIVERY_LOGS`) must contain
the clip's audio bytes. A correct guess without that evidence is `delivered: false`, no log at all is `unknown`. A
client that is not installed, and every run without `CUBASE_MCP_DELIVERY_LIVE=1` (model calls cost money), is
recorded as skipped with the reason. The report names client version, transport, result shape, guess, score and
whether the client abstained. CI runs `tests/audio_delivery_test.py`: the clip holds exactly the pairs on record,
no metadata carries the answer, guesses are recorded once, and the runner's skip, opt-in and evidence rules, with
stand-in clients.

**Code Mode** (Codex) is a separate path: there the model itself picks blocks from the tool result. Cubase emits
text first, so take the audio block explicitly and fall back to text when there is none:

```js
const r = await tools.cubase_mcp.preview_audio({ file, kind: "audio", media: true, revision });
const a = r.content.find(b => b.type === "audio");
if (a) audio(a);   // hand the audio block to the model
else return "no audio arrived: " + r.content.map(b => b.text ?? "").join("\n"); // text-only fallback
```

`audio(...)` and `result.content` are named as in Codex's Code Mode description; how a tool is addressed
(`tools.cubase_mcp…` here) depends on the Codex version. See the Codex results below.

The same probe serves as its test: with `--control missing-audio` the model must report that nothing arrived.
Delivery is never inferred from the model's answer.

**Live check against Cubase** (opt-in, a disposable project): `export_mix` of a few bars, then `preview_audio`
with `kind: "audio"`, `media: true` and the render's `revision`. Record client and version, model, transport
(HTTP or stdio) and the result shape (`content` block types, `structuredContent`), and check the client's session
log for the audio as above.

### Results

| Date | Client | Conditions | Delivered | Notes |
|---|---|---|---|---|
| 2026-12-18 | Claude Code 2.1.347 (`claude -p`, HTTP) | direct, direct + structuredContent, control | no, no, n/a | The client saves MCP audio as a file in `tool-results/` and tells the model the path; the model hears nothing and abstained in all three runs (as the prompt asks) |
| 2026-12-18 | Codex | all | skipped | not run on that date |
| 2026-12-19 | Antigravity in Gemini for Mac 1.159 (gemini-4-neon-high, HTTP), by hand with Cubase | `preview_audio` with `media: true`, `mixed` and `content_only` | no, no | The session log holds only the text; the model said that no audio block came |
| 2026-12-19 | the same | the client's `read_file` on the render's `file` | **yes** | The session log holds the WAV as a media item of that step. 8 of 8 random tone pairs (up or down) named correctly, 1 in 256 by guessing; the notes were removed from the project before, and no other tool was called. One clip |
| 2026-12-19 | the same, agy 1.5.31 | a probe server in the place of Cubase, one call each in random order: audio block, resource link to a WAV, embedded WAV (365 kB and 2 MB), image block, nothing (control) | image only | The audio block and the link vanish without a note. An embedded WAV is saved to disk and the model gets only its path. The model named the picture's colors and said "nothing received" for the other five, the control included |
| 2026-12-19 | the same, with Cubase | `preview_audio` with `media: true`, which now also saves the excerpt as `media.file` | **yes**, by the file | Not told about the file, the model opened it because the answer's note says so. The session log holds the WAV. 8 of 8 new random tone pairs correct |
| 2026-12-19 | the same | four file formats, 6 random tone pairs each, by ear | **yes**, all four | AAC in .m4a 6 of 6, raw AAC 5, FLAC 5, 16 kHz mono WAV 6. The client resends all media with every request, at most 24 MiB in total: eight 26 s WAVs ended a chat. So `media.file` is now an .m4a |
| 2026-12-27 | Codex Desktop, codex-mcp-client/0.180.0-alpha.5.1, HTTP, Cubase Pro build 7d15b3efd370 | Code Mode, mixed and content_only | audio in both | One blind trial, 4/4 directions correct. Same render in both calls. Desktop model ID unverified. |

### Codex transport check, 2026-12-27

Use an audio-capable model. For **direct MCP** set `media: true`, `kind: "audio"`, and
`result_mode: "content_only"`. In the tested client, a direct call with `structuredContent` forwarded only
the JSON. **Code Mode** can use either result shape with the explicit audio selection above. When the block
is absent, report that no audio arrived and label any subsequent findings as measurements only.

| Fixture response | Direct MCP | Code Mode |
|---|---|---|
| Text and WAV | identical WAV | identical WAV |
| Text, WAV and structuredContent | JSON only | identical WAV |
| Text and structuredContent, missing-audio control | no WAV | no WAV |

For this separate transport test, Codex CLI 0.180.0-alpha.5.1 used the gpt-6.3-astra audio-capable catalog
profile and the HTTP fixture from `tests/audio_delivery.py` with get_clip marked read-only. A local Responses
endpoint requested get_clip directly or via Code Mode and inspected the next outgoing request. Each positive
cell matched the source WAV by SHA-256 after base64 decoding. No inference was performed by this endpoint.
A profile without audio input omitted the audio even in Code Mode.

For the desktop trial, import a fresh undisclosed four-pair clip with `import_audio`, render bars 1–4
(end exclusive, 120 BPM, 48 kHz), then preview the same revision in both modes. The two audio blocks were
byte-identical. The first listening answer was recorded before scoring with submit_guess. The desktop log
did not independently confirm the payload. The wire check above is separate evidence for the CLI.

### Songwriting pilot with a client that hears (one brief)

2026-12-19, Antigravity in Gemini for Mac, brief g1 ("Small Talk"), method `variants`, at most 6 sung lines. One run with
one synthetic voice: it shows what the model can hear, not whether listening makes better hooks.

- **Usable hook**: 8 candidates, 5 ideas, 5 sung lines, 30 minutes, no budget violation.
- **It hears differences**: two auditions of two rounds, each with two hidden controls (a copy, and a copy at -3 dB).
  Every pass that reported on the controls named both pairs. The rejected hook's high note was placed at 15.3 s; the
  score has it at 15.27 s. Smaller onset differences (0.3 s) were not always right.
- **It hears faults**: all passes noticed "weether" and "neever" for `wea-ther` and `ne-ver`. A measurement of the vowel
  confirmed it. The model respelled the words, sang again and heard that they were right.
- **Its preference is not stable**: in both auditions the agent that wrote the hooks voted for idea A and a fresh
  agent without that history for idea C. The model recorded `stable: false` itself. Do not read one vote as a
  verdict; the musician still chooses.
- Not blind throughout: the author had heard the MIDI sketches by name before the first audition.



The question: is client-side conversion with the tempo map good enough to place a transcription (onsets and
releases in seconds) at its bars? Or should the server convert?

| | Client converts with `project_overview`'s tempo list | `map_project_time` |
| --- | --- | --- |
| Calls for 64 notes | 1 read, then the conversion in the client | 1 |
| Tempo ramp | The client must rebuild Cubase's ramp: linear in beats, so seconds grow logarithmically. A step-wise guess is off by up to half the ramp's tempo difference times its length. | Converted by the same map Cubase plays |
| Tempo track off | The client must know that the fixed tempo overrides the tempo list | Read with the snapshot (`time_map.tempo_track`) |
| Meter change | The client counts bars per signature | Done for it |
| Note lengths across a change | Converted separately by the client, or wrong | Start and end separately, `length_beats` |
| Payload | Tempo and signature lists | About 120 bytes per time, 2000 at most |

Client-side conversion is exact only when the client reimplements the ramp formula and the fixed-tempo rule. So
the server converts. The live suite checks the result against Cubase's own readback: the part positions of bars
3 and 5 across a ramp (within 2 ms), a round trip back to the bars, beats inside the ramp (within one tick) and a
3/4 bar. It also checks that no change set or undo step is made. Beat estimation and aligning a reference stay
with the client.
