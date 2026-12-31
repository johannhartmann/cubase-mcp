---
name: cubase-delivery
description: Get a finished mix out of Cubase as release files - check it before export (clipping, true peak, loudness, silence at the ends, phase, balance against a reference), export the versions that are asked for (full mix, instrumental, a cappella, stems) with the same range and tail, check every written file and its AAC, MP3 or Opus preview, and hand over a delivery sheet. Use when the musician wants to export, deliver, release or send a song, wants a release check, or asks whether a mix is loud enough or safe for streaming. Not for a mix problem heard in one passage (use cubase-mix-by-ear) or choosing between versions of the song (use cubase-song-audition).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills. Codec previews need an encoder on the machine; one that is missing is reported.
---

# Delivery and release check

**Trigger example:** "The song is done. Give me the master, an instrumental and stems for the label, and tell me if
anything is wrong before I upload it."

Follow `cubase-tool-guide` for the rules of every change and `cubase-listening` for everything judged by ear. The
result may be "ready as it is"; it may also be "not ready", with the reason at a time in the song.

## What this skill can and cannot change

- It renders, measures, listens, writes files and checks them. It never saves the project on its own.
- MCP for Cubase cannot reach the **output bus** (Stereo Out): no plug-in, limiter or level there. Say so plainly. If the
  project already sends every channel to one group track (a mix bus), that group's inserts and strip can be used,
  with the musician's agreement. Do not reroute the project into a new group without asking: it changes every
  channel's output.
- A version can get a file gain (`versions[].gain_db`, the file becomes 32-bit float). That changes the level of the
  file, not the mix; it cannot remove clipping that is already in the render.
- Mastering processing (limiting, final EQ, dither, metadata, ISRC codes) stays with the musician or a mastering
  engineer unless a mix bus exists. Name what is left for them.

## 1. Agree what is delivered

Ask, or take from the brief, before anything is rendered:

| Question | Why |
| --- | --- |
| Which versions (full mix, instrumental, a cappella, TV mix, stems per group)? | Each becomes one entry in `versions` |
| Where does it go (streaming, a label, a mastering engineer, video, broadcast, a podcast)? | It decides the loudness and true-peak advice |
| Which range, and how long a tail? | Every version gets the same start, end and tail |
| Which folder, and may files be replaced? | `folder`, `overwrite` |
| Is changing the mix allowed, or only checking? | Changes go through a change set, or not at all |

Delivery specs from a label or distributor beat the general advice below. A mastering engineer usually wants no
limiting, peaks well below 0 dBFS and no loudness target at all: ask.

## 2. Find the range

- `project_summary`, `get_markers`: the song's start and end, the sections. A cycle marker for the whole song can be
  passed as `section`.
- The end is where the last note or tail has died away, not the last bar line: render with `tail_s` (2 to 6 s for
  reverbs and delays) and check the end for a cut-off tail.
- The start: no count-in, no click, no silence longer than the musician wants.

## 3. Check before export

Resolve each stem with `find_tracks` and check the first and last overlapping clips with `find_events`.
For an empty stem, follow `trace_signal` through groups, inspect sends and compare the stem render with
the full mix. Check whether a group and its children appear twice in the delivery plan. Report unintended
mute or disconnection before export. Do not repair routing or normalize project faders during a file check.

Render the whole range once and measure it: `analyze_audio` over the range (or `export_mix`, then `analyze_audio`
with `file`). Read:

| Measurement | Look for |
| --- | --- |
| `clipping`, peak, true peak | Any clipping is a finding. True peak above about -1 dBTP is likely to clip after lossy encoding |
| Integrated loudness, loudness range | Where the song sits; how much it moves between quiet and loud parts |
| Loudness timeline per bar | A section that jumps or drops unintentionally |
| Silence notes | Silence at the start, at the end, or in the middle |
| Stereo correlation, width | Negative correlation: phase problems that collapse in mono |
| Bands | A band far off from the rest; compare with a reference before calling it wrong |

Then listen (`cubase-listening`): the start, every section change, the loudest passage and the end. Use
`review_mix` over the loudest section for places worth hearing. If the musician gives a reference recording,
`compare_reference` over matching sections (`level_matched` shows tonal balance without the level difference).

### Loudness: advice, not a rule

Streaming services turn loud songs down to their own reference level (commonly published values: about -14 LUFS
integrated for Spotify and YouTube, about -16 LUFS for Apple Music; check the current values for the service that
matters). A master louder than that gains no loudness there, only less dynamics. Quieter is fine. Broadcast uses
-23 LUFS (EBU R 128) or -24 LKFS; podcasts often -16 LUFS. Never push a mix toward a number without the musician
asking for it, and never call a level wrong because of a genre.

### Fixing what the check found

Only with the musician's agreement, inside a change set (`begin_changes` with their words):

- Clipping caused by one track: find it (`analyze_audio` with `tracks`, `compare_tracks`), then lower it with
  `tune_to_target` (a measured change, for example `change: -1.5` on that track) or `set_mixer`. Re-render and listen.
- Overall overs with no mix bus: lower every channel by the same amount only if the musician agrees; otherwise the
  version's `gain_db` lowers the file (it does not undo clipping inside the render).
- A heard problem in one passage: hand over to `cubase-mix-by-ear`.
- After any fix: render again, measure again, compare with the earlier render (`analyze_audio` with `compare_to`),
  and listen to the changed places.

## 4. Export the versions

1. `export_delivery` **without** `confirm`: the preview. Check:
   - the range and tail, and the tracks each version plays, by id;
   - errors (unknown or ambiguous tracks, existing files, duplicate names) and warnings (muted tracks, a solo already
     on, MIDI tracks without audio). A muted track that should play is fixed before export, with the musician.
2. Show the plan to the musician; then call it again with `confirm: true`, and `encode` with the codecs that matter
   (`["aac", "mp3"]` for streaming previews, `"opus"` where it is used).
3. Versions:
   - the full mix: no `tracks`, no `without`;
   - an instrumental: `without: ["Lead Vocal", ...]` (every vocal track);
   - an a cappella: `tracks: [vocal tracks]`;
   - stems: one version per group of tracks, all with the same range and tail, so they line up when summed.

## 5. Check what was written

- Every version should be `verified`. Read the problems of any that is not: length against the expected length,
  silence, clipping, a different sample rate or channel count.
- `alignment`: all versions the same length and rate. `session`: the project's mutes and solos are as before.
- Codec previews: true peak and samples over full scale **after** decoding. Overs there mean the master needs more
  headroom for lossy formats.
- For files that already exist (from an earlier export, or from the musician): `check_delivery` with `files`,
  `expected_seconds` and `encode`.
- Listen to the start and end of each written file, and to one passage per version (an instrumental with a vocal
  left in is a common mistake).

## 6. Hand over

A delivery sheet:

- per file: name, length, sample rate, channels, integrated loudness, true peak, verified or the problems, the codec
  previews' true peak and loudness change;
- what was heard and where (times in the file), and what was only measured;
- what was changed in the mix, with the change set id to take it back, or "nothing changed";
- what is left for the musician: mastering processing on the output bus, dither, metadata, codes, the upload itself;
- the folder (`delivery.json` lists the files).

Say "not ready" when something would be heard by a listener (clipping, a cut tail, a missing vocal in the full mix,
silence that does not belong). Measurements alone that no one would hear are notes, not blockers.

## When exact reconstruction is required

For a linear master, export the mix and disjoint stems together with identical boundaries and no individual gain changes. Reuse the same vocal print inside this delivery. Independent performances belong to a separate musical check. Bus compression or limiting can prevent an exact sum.

Run `check_delivery` on the actual float32 WAV files. Supply one `files` object with `role: "mix"` and at least two with `role: "stem"`, each with its absolute `file` path. List stems in summation order, backing first, then voices in project order. Leave controls and alternative mixes untagged. Never substitute a second mix for the sum.

Require `reconstruction.status` to be `exact` for an exact delivery. Report `different_samples`, `first_difference_frame` and `max_abs_error` for `different`, or the reason for `incompatible`. File verification and alignment alone cannot establish reconstruction. A mismatch warrants a routing and gain check, not a musical downgrade.
