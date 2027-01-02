# Editable audio comping (#137)

Use [cubase-comping](../../.agents/skills/cubase-comping/SKILL.md) with
[get_audio_takes](../tools.md#get_audio_takes), [preview_audio_take](../tools.md#preview_audio_take)
and [apply_audio_comp](../tools.md#apply_audio_comp). For a clean audition, supply an empty
audio channel without inserts first. Verify bus and master processing separately.

The edit clones source events on the destination, trims in project samples and adjusts
each clip offset by the exact trim. On one track the clones retain their native lanes
and receive higher priority. This avoids splitting competing original events, which
can change the winner outside a cut. With separate tracks, duplicate the lead without
parts and include all source tracks. Original overlapping events are muted in the same
undo step. The entire affected range must be covered. Track mutes are unchanged.

The optional native Audio/Crossfade command adds a second undo step. The returned
events verify placement, offsets, mute state and fade lengths. Curve shape follows
the user's Cubase settings. Check the rendered result. A tied priority is reported as
unknown, including during overlaps. A lane ID is scoped to the current inventory.
After any edit, reload or project switch, get a new inventory and check the map.

## Runtime requirements

Both platforms use the same sample planner and native object interfaces. A missing
priority setter limits promotion to a full pass with reversible source muting or a
temporary audition. Missing transform evidence prevents using that event as a
source. Stretched, pitch-shifted and nested parts are unsupported. Handles stop
at visible event edges. Unavailable undo history or command dispatch prevents
verified temporary playback or native transitions. If another edit takes ownership
of the undo history, automatic restoration stops to protect that edit. Inspect the
receipt and current events before any selective cleanup.

## Verification

Run `python tests/live_audio_comp.py` in a new disposable 48 kHz project with
linear crossfade defaults and a clean stereo output. The test generates eight
distinguishable mono signals, exercises lanes and a duplicate lead, then removes
its own tracks. Never save this temporary project. A six-second export is compared
sample by sample to sources 2, 3 and 7 with cuts at 2 and 4 seconds. One gain
is fitted over the first second to allow for mono panning. No time shift is fitted.
At overlap index i, the two weights are 1 − i/4800 and i/4800. The absolute
peak tolerances are 1e-6 outside and 1e-4 inside, allowing for endpoint rounding
in the native fades. The comparison on separate tracks includes the originals to
detect doubling.

### Vocal fixture

Cubase Pro 16.0.10.208 on Windows x64, 48 kHz, 120 BPM. Eight original
nine-second Omnivocal Sophie performances of the same three short phrases.
Normalized instrument parameters in order of air, power, formant and attack
(indices 3, 6, 1, 2 on the tested instrument) were

| Take | Air | Power | Formant | Attack |
|---|---:|---:|---:|---:|
| 1 | .55 | .60 | .50 | .53 |
| 2 | .80 | .43 | .48 | .30 |
| 3 | .50 | .73 | .52 | .65 |
| 4 | .30 | .68 | .44 | .47 |
| 5 | .75 | .57 | .53 | .42 |
| 6 | .67 | .80 | .58 | .67 |
| 7 | .35 | .76 | .49 | .80 |
| 8 | .60 | .64 | .48 | .60 |

For native lanes, cycle-record the eight renders through an internal group,
switching the feeding channel in the silence at each wrap. Check each pass
against the corresponding file. On this run the first pass started at clip
offset 48000 and each subsequent pass advanced by 432000 samples. All eight
correlations rounded to 1.00000 over 0.5–8.6 s. The second fixture uses the
same files on eight stereo tracks. Keep a clean copy of all media.

The request was to make one editable lead, favor expression, keep the second
verse from take 3 and preserve all recordings. Listening at matched levels
suggested the following map. The timing is programmed identically, so these
are primarily differences in delivery and tone.

| Range (s) | Take | Listening decision |
|---|---:|---|
| 0–3.05 | 2 | Softer entry on “let” around 0.80 s. Keep the whole phrase including the vowel release. |
| 3.05–5.95 | 3 | Locked verse. “Draw” enters at 3.75 s before the 4 s bar line. Keep it through the release of “line” around 5.5 s. |
| 5.95–9 | 7 | Clear attack on “stay” around 6.60 s and a connected ending through about 8.5 s. |

## Windows live results

Both fixtures included a deliberate dropout on take 6 from 1.50 to 2.10 s,
created by splitting and muting the center event. Take 2 covered this interval.
For both, the two 480-sample fades centered at 3.05 and 5.95 s left the locked
3.60–5.65 s region entirely on take 3. Auditions of its inactive lane used a
clean duplicate (`rv_b53d72792cf0`) and the lead (`rv_3bc0ccebcd23`).
The separate-track audition was `rv_3fa013adab23`.

| Fixture | Read-back clip offsets including overlap | Lead export | Whole project |
|---|---|---|---|
| Cycle lanes 1, 2, 6 (zero-based) | 480000, 1058160, 2925360 | `rv_620f81b8f266` | `rv_953578ca294f` |
| Eight separate tracks and a duplicate lead | 0, 146160, 285360 | `rv_2ea957cb1d9d` | `rv_1f1c7c196cc0` |

The isolated joins (2.30–4.20 and 5.30–7.10 s) kept the audible breath
between phrases without a click or repeated syllable. Both nine-second renders
played as one lead. This fixture had no instrumental backing. With unrelated test
tones muted, the whole project matched the corresponding export within 8e-10
on both channels. The three vocal regions each correlated to 1.0000000 with
the intended take. Render IDs identify local observations, not downloadable assets.

Both deterministic layouts measured peak errors of 7.46e-9 or less outside
transitions and 4.28e-5 or less inside. Both passed cancellation by closing the
progress stream, preview restoration, rejection of a repeated write with the
old revision, source file hashes and undo with selection, position, mute and
solo checks. A partial edit at 1–5 s left every outside sample unchanged.
Removing only its generated events restored the original render bit for bit
and preserved a later track rename. A mismatched project ID and insufficient
handles both stopped before editing.

The measurements above are from Windows x64. On macOS, when source events overlap the
destination, validate the priority setter between the priority and vertical accessors.
Muting higher-priority events can leave later slices silent even when event readback
looks correct. If the setter is unavailable, refuse the edit before changing the project.
Temporary edits use Cubase's undo history and can displace an existing redo branch.

On Apple silicon with Cubase Pro 16.0.10.208, the 48 kHz synthetic test measured
the same peak error for native lanes and separate tracks, below 8e-9 outside
the fades and 4.3e-5 inside. Both cases restored the original inventory on undo.
