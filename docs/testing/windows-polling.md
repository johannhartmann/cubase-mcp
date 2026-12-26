# Background polling: Windows validation, 2026-12-26

Tested locally with Cubase Pro 16.0.10.208, Windows x64, using the common watcher implementation.
The previous installed MCP 1.0.3 binary reported source hash `f22865071aae`; the tested fixed binary
reported `0479bdeaba7a` (SHA-256 `A2DA8011F50998B343ADE2151BAD5A156056B173133EB2E45AB47AAD6064814D`).
Build identities describe this test; they do not enable or disable compatibility.

## Fixture and method

`Polling-Large-150.cpr` contains 100 empty mono audio tracks and 50 empty mono group channels.
Cubase shows 153 entries including its output/folder entries. No clips, instruments or effects were loaded.
This exercises the large channel count behind the reported polling stalls. It is not a dense production
arrangement and does not establish performance for tracks containing many thousands of events.

Each sample run lasted 45 seconds. `tests/windows_ui_latency.py` sends read-only `WM_NULL` messages to the
Cubase project window approximately every 50 ms, with a five-second timeout. There were no MCP calls during
sampling and no concurrent compilation. A short portable test run overlapped the beginning of the old-build
baseline; the later fixed-build measurements ran without tests. These are message-dispatch measurements,
not rendered-frame or audio latency measurements, and are individual local runs rather than a statistical
benchmark across machines. The polling interval includes the time spent waiting for each response, which
explains the smaller baseline sample count.

| State | Samples | p95 ms | p99 ms | Maximum ms | Samples over 100 ms |
|---|---:|---:|---:|---:|---:|
| Previous installed build; no listener | 366 | 153.783 | 2006.967 | 3009.530 | 35 |
| Fixed; no listener | 890 | 0.597 | 1.222 | 2.917 | 0 |
| Fixed; active listener | 889 | 0.732 | 1.407 | 3.238 | 0 |
| Fixed; global pause | 890 | 0.440 | 1.341 | 2.195 | 0 |
| Fixed; default paused | 889 | 0.622 | 1.436 | 2.633 | 0 |
| Fixed; extension removed | 889 | 0.743 | 1.771 | 3.327 | 0 |

No run timed out. The old build had nine samples exceeding one second. Summaries and the pause-counter
evidence are in [windows-polling-results.json](windows-polling-results.json). Raw local samples are retained
under `build/polling-*.json` (ignored by Git).

## Functional and suspension checks

- **No listener:** after loading the fixed build, `passes` and `ui_jobs` remained zero throughout 45 seconds.
  Diagnostics did not activate background polling.
- **Active listener:** the lease was refreshed immediately before sampling. The content snapshot was complete;
  completed mixer sweeps increased from 3 to 21, and UI jobs from 8,192 to 51,431. The fast result therefore
  includes functioning background reads. Native UI jobs are separate from message samples: the maximum
  recorded job duration was 18.03 ms in this run and 22.14 ms after a later reload. The 16 ms cooperative
  budget cannot preempt a single native call and is not a hard deadline.
- **Global pause:** with `{"paused":true}`, `passes=1179`, `ui_jobs=61212`, and `mixer_sweeps=25` stayed
  unchanged for 45 seconds.
- **Default pause:** with `{"default":"paused"}`, `passes=1329`, `ui_jobs=69537`, and `mixer_sweeps=28`
  stayed unchanged for 45 seconds. The original access configuration was restored after both tests.
- **Resume:** fresh content and mixer snapshots completed after pause was lifted.
- **Manual UI changes:** muting Audio 01 produced `mixer.changed` with `mute: false -> true`; Play and Stop
  produced `transport.started` and `transport.stopped`. Renaming Audio 01 to Polling GUI Test produced
  `project.edited` with `change: renamed`. All were attributed to the user, not an MCP client.
- **Remove:** clicking the extension's X caused `watch: host processing off`, `MCP server stopped`, and
  `watch: stopped` in the same logged second. The endpoint refused connections; the log remained unchanged
  through the following 45-second measurement. Reloading the extension restored the endpoint, a complete
  content snapshot and two complete mixer sweeps.

The toggle beside the extension name was initially mistaken for a power switch. Inspection of the installed
`Skins/skin.srf` established that `FlowRackSlot` binds it to `ShowEditor`. It shows/hides the editor and does
not deactivate the plug-in. No native activation-layout probes or guessed offsets from that investigation
are part of the change.

## Automated coverage and limits

The Release build succeeded and all 14 CTest groups passed. These include unknown Windows build identities,
moved/missing/ambiguous native dependencies, interface target revalidation, DLL factory/status checks,
standard bypass parameter exposure and activation calls, and portable background-read tests. The latter
exercise cancellation after enqueue, cross-thread cancellation, cumulative UI budgets, uncharged queue waits,
scope cleanup, nonblocking resolver access and deferred cold dependency preparation.

The watcher, scheduler and snapshot readers are shared by Windows and macOS. This session did not build or
run Cubase on macOS, and did not perform native Arm64 testing. Dense individual tracks can require further
paging: a track whose scan cannot finish within the cooperative budget is deferred instead of being reported
as a complete snapshot. Manual part/note-selection events and dense-track completion were not validated by
this empty-channel fixture.

To repeat the measurement, load a disposable copy of the same fixture, finish builds and cold discovery,
establish the desired access/listener state, then run:

```powershell
python tests/windows_ui_latency.py --pid <Cubase-process-id> --seconds 45 --out build/ui-latency.json
```

For an active run, establish complete content/mixer baselines and refresh the event lease immediately before
sampling. Read diagnostic counters before and after the sample window, never during it. A paused or inactive
run must show unchanged work counters; a fast but incomplete active scan is not a successful functional test.
