# First manual passage review

## Failure and fix

`review_passage arm` previously captured the passage and event cursor without
keeping the project observer active or waiting for its baseline. When observation
resumed, the first manual edit could become the baseline instead of producing an
edit event. Polling events before editing concealed this failure.

An armed review now owns an event-listener scope until it is disarmed or stopped.
Arming waits on the worker thread for the existing bounded observer scan and the
last tool-change notification grace period. It holds the change lock while
capturing the passage baseline. Cancellation, an inactive observer, unavailable
notifications, a project switch and a 20-second timeout produce explicit errors.
The implementation is shared by macOS and Windows and adds no host-version gates.

## Reproduce with real editor input

Use a disposable empty project and keep the same MCP client identity throughout.

1. Restart Cubase, or let event interest expire for more than 60 seconds with no
   armed review. Confirm `cubase_status.watcher.stage` is `suspended`.
2. Create a MIDI track with a short note fixture. Open its Key Editor and select
   the notes before arming. Save the original project snapshot for cleanup.
3. Call `review_passage` with `action: arm`, the track, a range containing those
   notes, `analyses: ["harmony"]` and `settle_s: 0.5`. After success, the watcher
   must report `content_snapshot_complete: true` and must not be suspended.
4. Do not call `get_events` or `review_passage check` before the edit. Press Up
   once in the Key Editor, then call `review_passage check` with `wait_s: 10`.
5. Expect `ready`, one user edit, close/open voicing alternatives and a revision.
   Compare notes before and after the check: the review must change nothing.
   A second check must be `idle`, with exactly one review delivered.
6. Disarm, remove only the fixture track and verify the original project snapshot.
7. Repeat with more than 65 seconds between arm and the first editor input,
   without event polling or review checks. This exceeds the event-interest grace
   period and tests the listener owned by the armed review.
8. After disarm and the 60-second interest grace period, confirm that the observer
   returns to `suspended` and its UI job counter stops increasing.

## Windows validation

Tested with Cubase Pro 16.0.10.208 x64 and plugin source hash `5d077e5d13bc`.
This identifies the tested host, not a supported-version restriction.

- Windows Release build succeeded; all 15 CTest groups and 17 offline live-harness
  tests passed.
- Cold observer: arm completed in 0.779 seconds, after a complete five-note
  snapshot. The first real Key Editor edit was recognized; check ran 17 seconds
  after arm. No event polling or preliminary check was used.
- Idle interval: arm completed in 0.793 seconds. The first real edit after more
  than 65 seconds without polling was recognized; check ran 86.8 seconds after
  arm. Both cases delivered exactly one review, preserved the notes and verified
  complete cleanup.
- After disarm and expiration of the interest grace period, the observer returned
  to `suspended`; its UI job counter stayed at 8,216 across two reads one second
  apart. An earlier check during the grace period still observed polling, as
  expected.
- The targeted `review_passage` suite passed baseline readiness, assistant-edit
  exclusion, duplicate suppression and disarm checks. Its event audit and full
  cleanup passed. The runner still exits nonzero for the unavailable Windows
  debug-event branch; the real editor cases above cover that path separately.
  This is not a claim that the unattended suite has no skipped checks.

Local evidence is under `build/quality-live/`: `review-first-cold.json`,
`review-first-idle.json`, their prepare/verify logs, `review-first-targeted.log`,
`review-first-disarmed-final.log`, `review-first-final-build.log` and
`review-first-ctest.log`.
