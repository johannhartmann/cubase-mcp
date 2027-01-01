# Audio cleanup verification (#136)

[Workflow and limitations](../capabilities.md#audio-cleanup) · [Local detector](../../.agents/skills/cubase-audio-cleanup/scripts/cleanup.py)

## Reproduction

- Run `python tests/audio_cleanup_test.py` for local floor, opposite polarity,
  one-sided quiet pickup, masking, padding, alignment and repeat checks.
- The portable unit suite checks the shared region planner, exact offsets,
  non-millisecond positions, odd overlaps and invalid inputs.
- Run `python tests/live_audio_cleanup.py` only with a new disposable 48 kHz
  project and linear crossfade defaults. Keep the output clean at unity.
  The script generates two deterministic stereo files and removes its own
  tracks afterwards. It does not change Cubase's fade preferences.
- For the listening exercise use the original nine-second Omnivocal test
  performance from [take 7](../research/comping.md). Insert 48000 silent frames
  before original frames 126000 and 266400. Add low-level room noise throughout
  and brief low-level unvoiced test bursts at 3.53, 7.44 and 7.51 seconds.
  Raise the second phrase by a factor of 1.6 before import. Use two identical
  channels, a −2 dB event, 50/75 ms outside fades and a −7 dB post-fader send
  to RoomWorks. Use a separate, empty stereo track routed directly to the
  clean stereo output for the prints. Keep an unedited project copy.

## Windows x64, Cubase Pro 16.0.10.208, 48 kHz

The live project used a synthetic voice and controlled noise. The unvoiced
bursts are proxies for quiet attacks. There was no human vocalist.

The clip print differed from the imported PCM by at most 9.32e-10. A bounded
print of [1703, 21356) returned 19653 frames at offset 1703 with maximum error
1.75e-9. Event mode included the original gain and fades. The processed solo
render differed from the isolated print by up to 0.145 full scale with the
reverb send active. These checks cover one-to-one project-rate playback.
The file rate of external media, offline-edited multi-file clips, warp maps,
custom EQ and Auto Fade preferences were not independently inspected.

The detector compared channels individually. Two candidate gaps were excluded
to preserve breaths and pickups around 3.73–4.50 and 7.71–8.40 s. All times
below are half-open project frames. The native overlaps were 480 samples
centered at each cut. Measurements exclude the overlaps.

| Range | Purpose | Measured level change |
|---|---|---:|
| 131520–165120 | First noise window | −18.000001 dB |
| 216137–315431 | Loud second phrase | −3.000000 dB |
| 320640–352800 | Second noise window | −18.000000 dB |

An independent before/after print used a duplicate with the send disabled on
the duplicate only. All protected samples outside those regions and transitions
were identical. The outside fades remained 2400 and 3600 samples. The original
file hash and signal path were unchanged. The dry print and RoomWorks playback
kept the short noises before each pickup and the breath before “stay” around
8.4 s. The sustained ending was continuous. The isolated prints were
`rv_aa701c01db32` and `rv_c1219a040a5f`. The two prints with send were
`rv_fd0db60f33c5` and `rv_b45df2f3eb39`. These IDs are local observations.

## Linked tracks and failure cases

One batch of 100 reductions on two microphones produced 201 events per track.
Both maps matched and retained a 37-sample delay. For each 96-frame linear
overlap, the expected weights were 1 − i/96 and i/96. Maximum absolute
errors were 1.79e-8 and 1.68e-8 or less (tolerance 1e-6). This validates
the linear preset used here. Other curve presets, including equal power,
remain unverified. Only the current native preset is exposed.

A normal edit took one undo step. The native crossfade command added one
more. Undo restored the event maps and original audio exactly. Missing last
mic, mismatched project ID, insufficient overlap, stale retry and a manual
fade after preview all stopped the write. The manual fade survived. Closing
the dry print stream restored the inventory. Cancelling the 100-region
request returned HTTP 202 and left both original events in place. A separate
trim started at frame 137 and retained that clip offset. Mute and individual
51/63-frame fades read back correctly.

Live macOS and Windows ARM verification remain outstanding. This test adds
no new private addresses, layout offsets or build-identity checks.
