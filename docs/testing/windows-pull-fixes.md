# Windows follow-up fixes for 36eefba

Tested locally on 2026-12-26 with Cubase Pro 16.0.10.208 x64 and MCP 1.0.3.
The final locally built plugin reports source hash `466a548c3824`; installed SHA-256:
`27F6DD25E55D69CC641A6F2B0778A853DC897A02C519B013C0D6716898577950`.
The initial follow-up build was `cb9029cb5e89` (see results below).
These identify test artifacts, not supported-host allowlists.

## Changes

- Coordinate metadata preparation and synchronous UI dispatch on the calling
  worker before enqueueing the host operation. The shared gate prevents a
  metadata worker from taking the resolver mutex halfway through an edit.
  Background reads defer; UI callbacks retain nonblocking resolver access.
  Both macOS and Windows dispatch use this common mechanism. Diagnostics keep
  their nonblocking behavior, and modal-dialog handling stays on its separate lane.
- `set_insert` uses the existing scoped dialog responder only after an exact
  replacement/removal has been authorized with `discard:true`. Existing windows
  and Cubase's persistent dialog preferences are left alone. Its helper wakes
  immediately on completion instead of adding a fixed shutdown delay.
- Classify project notifications during an active client operation as client
  notifications, even when that operation lasts longer than the previous
  settling window. Preserve already recorded external notifications. An operation
  scope finishes attribution even if later recovery bookkeeping throws.
- Root notifications arriving while the baseline is incomplete have no reliable
  author: automation recording also produces them after a tool returns. Report
  these as `by: unknown`, with `observation_gap` and `may_conflict_with`, rather
  than claiming a user edit. They still increment the conservative undo conflict
  counter. Event schemas/filters expose unknown separately; passage review checks
  content and reports uncertain provenance instead of absorbing it as a client edit.
- Scale-test cleanup includes a partially imported test track whose failing call
  did not return an ID. Cleanup requires the original project identity, and
  temporary files still held open by Cubase cannot mask the primary failure.

## Automated checks

All 14 Windows/portable CTest groups and 12 Python live-check tests passed on the first fix build.
After the final attribution changes, the affected unit and background-read groups
were rebuilt and rerun successfully; the final binary was then exercised live below.
The new concurrency tests cover both lock acquisition orders, multiple resolver
reads during one UI mutation, immediate background deferral, and nonblocking
reports. Notification tests cover long client operations and later manual edits.
Unknown-build/moved-method tests, static Windows adapter inventory and host
installation discovery with an unknown version also passed.

## Dense existing test project

`Design-Performance`: 155 tracks, 20,000 MIDI notes. Summary/selection agreement,
post-edit snapshots and restoration of the original project content passed.

| Check | Result |
| --- | --- |
| Complete snapshot after edit | 0.359 s |
| Complete snapshot after restoration | 0.566 s |
| Status, 10 calls | median 21.49 ms; maximum 41.48 ms |
| Single-channel mixer read, 10 calls | median 14.86 ms; maximum 29.47 ms |
| Project summary, 10 calls | median 124.34 ms; maximum 132.26 ms |

These are MCP response/snapshot measurements, not hardware audio-underrun or
mouse/keyboard latency measurements. No native macOS or Arm64 runtime was
available for this follow-up. No release was performed during these tests.

Evidence is in `build/pull-live-fixes/` and `build/pull-windows-fix-build.log`.

## First live pass (`cb9029cb5e89`)

The full scale scenario passed: 150 stereo audio imports, all spectral contributions
in exports at 100 and 150 tracks, isolated muting of track 101, playback progress,
20,000 MIDI notes imported/read back, and full project restoration. Dense snapshots
in this scratch project took 1.90 and 1.29 seconds. Evidence: `scale.log`.

Eleven targeted function groups passed without manual dialog assistance. Their
aggregate event check still found one raw notification at 15:01:05 UTC while the
suite was recording send/plugin automation with W enabled. The last parameter
setter had returned at 15:01:04.688; continued host recording cannot be assigned
to an author from the root notification alone. This led to the explicit unknown
classification above. This first targeted run is therefore **not** a clean pass;
its log is preserved as `targeted.log`.

## Final build: targeted regression and real UI edit (`466a548c3824`)

Repeated the same eleven function groups: **11 passed, 0 incomplete, 0 failed;
0 aggregate failures, 0 warnings, 136 seconds**. The insert-discard dialog required
no manual assistance. Project identity, tracks, tempo, meter, mixer, locators,
position and markers all matched their pre-test state after cleanup.
Evidence: `targeted-final.log`.

The live 2026-07-28 Events endpoint exposes `unknown` in its input/output schema.
Its real automation notification retains the observation-gap/conflict fields,
and matches neither a user-only nor a client-only subscription. Evidence:
`attribution-protocol.json`. This preserves uncertainty; it does not claim that
Cubase's unlabelled notifications can always be assigned to their real author.

The normal Windows review test cannot inject its simulated-user debug event.
Instead, a separate real-UI check created a disposable MIDI passage, proved that
an assistant edit was ignored and disarming stopped review, then armed it again.
Computer Use dragged its first MIDI part from bar 1 to bar 2 in Cubase. The journal
reported `by: user` with the correct track; review returned `ready`, provenance
`edit`, and both close/open voicing alternatives. The review did not change the
notes. Disarming and identity-checked fixture cleanup passed. Evidence:
`review.json`, `review-setup.py`, `review-setup.log`.

## Final build: repeated full scale test

`tests/live_scale.py` also passed completely on `466a548c3824`, including project
restoration: 150 stereo imports, spectral exports before/after muting track 101,
playback, 20,000 MIDI notes on one track, complete snapshots in **0.88 s and 5.22 s**
(both below the 10-second test deadline), and export under MIDI load. No resolver
collision, modal assistance, or cleanup error occurred. Evidence: `scale-final.log`.

At 150 audio tracks plus the dense MIDI track, ten-call MCP timings were:
status median 25.54 ms / max 37.85 ms; single-channel mixer median 7.28 ms /
max 11.37 ms; project summary median 140.26 ms / max 163.04 ms.
The largest observed individual background UI job was 27.05 ms against the
cooperative 16 ms budget; native calls cannot be preempted. This is not a hard
real-time bound or an audio-underrun certification.

The cleaned scratch project was closed without saving. `Design-Performance` is
open again as the only project, with 155 tracks and 20,000 notes; the loaded
plugin still reports `466a548c3824`. Both scale-test temporary directories were
removed after Cubase released their source files. Final evidence: `final.json`.
