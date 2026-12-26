# Design bottlenecks: implementation and live validation

Tested on 2026-12-26 with Cubase Pro 16.0.10.208, Windows x64. These identities describe the
measurements; runtime dependency validation remains version-open. Windows and macOS share the watcher,
project readers, tool contracts and read-budget machinery.

## Changes

| Bottleneck | Change |
|---|---|
| Full content/mixer scans in mutation hooks | Invalidate and coalesce an asynchronous baseline; account notifications independently of snapshot completion. Explicit undo/recovery fingerprints remain intact. |
| Dense-track scans restarting at the time limit | Resume at the next uncommitted part/note; only publish a complete snapshot. |
| Binary discovery / resolver lock on the UI | Prepare immutable metadata on workers; both foreground and background UI calls use nonblocking resolver access. Edits are never automatically replayed after partial mutation. |
| Eager loading of every track's parts | Track-only sessions by default; materialize parts when a caller needs them. |
| Expensive status heartbeat | Basic project metadata and cached feature states; no full track traversal or active feature probes. |
| Repeated iterator prefixes and track-path lookup | Revision-scoped shared track index and retained collection records. Native iterators are released within their UI job. |
| Overlapping macOS companion polls | One poll in flight; timer ticks dropped, explicit refreshes coalesced, assistant diagnostics throttled. |
| Entire renders in memory / waveform work on MainActor | Stream file segments; prepare peaks and difference files off the UI in fixed-size chunks; cancel stale loads. |

## Fixture and live results

A separate saved `Design-Performance.cpr` was copied from the earlier 150-channel scratch project.
It contains 100 empty audio tracks, 50 empty group channels, output/folder entries, and one unassigned MIDI
track with 20,000 short repeated C3 notes at velocity 1. This is a silent synthetic load fixture, not a
production arrangement or a plug-in DSP/audio-underrun benchmark. Playback was not started.
Cubase initially displayed 154 entries; adding an empty MIDI track during the test increased this to 155.

The main measurement build reported source hash `e8e8fc98fe96`, DLL SHA-256
`B963B4315FEF1C061406D9EAC457017EFB2C09A141421484500CDD79B78B3320`.
Raw local evidence is in `build/design-performance/` (ignored build artifacts).

- Cold event subscription: 59 ms; a complete content snapshot reported 154 tracks and exactly 20,000 notes
  after 15.0 seconds, including startup metadata preparation and late project-load notifications.
- Active observation survived adding a track and eight consecutive mixer edits. The next complete snapshot
  reported 155 tracks and 20,000 notes, 6.14 seconds after the final measured request sequence.
- Warm `cubase_status`: 12-16 ms across five calls; single-track `get_inserts`: 4-6 ms;
  single-track `get_mixer`: 5-6 ms. Eight `set_mixer` calls took 121-200 ms each.
- The first explicit `add_track` request took 12.4 seconds because it prepared the immutable dependency
  catalog on its worker. This is still a cold-start cost; it is not included in the warm timings.
- A manual track rename through Cubase's UI produced `project.edited` with the correct old/new name and
  affected change sets. A revert preview refused whole-history undo across that hand edit and proposed
  deleting only the track created by its own change set. The preview was not applied.
- Selecting all 20,000 notes through Cubase's Edit > Selection > All menu produced `selection.changed`
  with `note_count: 20000` after 5.23 seconds. Part selection also appeared in the event stream.
- Global pause and default-paused mode each left `passes`, `ui_jobs` and `mixer_sweeps` unchanged over
  15 seconds. The original access configuration was restored; work resumed afterward.
- After the event lease expired, a further 15-second observation found the watcher suspended with unchanged
  UI-job counters. Status requests did not renew the lease.

`tests/windows_ui_latency.py` sampled the main window with WM_NULL for 45 seconds per case, without MCP
calls or builds during sampling. It measures message dispatch, not frame presentation or audio latency.

| State | Samples | p95 | p99 | Maximum | >100 ms / timeouts |
|---|---:|---:|---:|---:|---:|
| Active watcher, dense track | 888 | 0.891 ms | 1.569 ms | 7.891 ms | 0 / 0 |
| Active watcher, all 20,000 notes selected | 889 | 0.707 ms | 1.726 ms | 6.159 ms | 0 / 0 |

The largest individual background UI job observed including cold startup was 32.50 ms. The 16 ms budget
is cooperative: native calls and the linear reference capture of a collection cannot be interrupted.
Field reads are sliced, but an arbitrarily large native collection is not a hard real-time workload.

An intermediate implementation retained native iterators between UI jobs and Cubase aborted when a track
was inserted during observation. The same import succeeded without observation. The implementation was
changed to retain object references, never live native iterators. Adding a track and manual editing with
active observation then passed. Do not reintroduce native iterator lifetimes across UI turns.

## Automated coverage and limits

The Windows Release plug-in and companion build succeeded. All 14 CTest groups passed, including unknown
build identities, moved/missing/ambiguous methods, interface revalidation and the standard VST activation
checks. New portable checks consume 50,000 records across more than 1,000 simulated UI slices with no
skips or duplicates, retry uncommitted records, and refuse resolver waits/cold discovery on the UI thread.
Passive tool contracts are checked separately.

The macOS player test now covers asynchronous loading, cancelled-result rejection, multi-chunk waveforms
and a chunked B-minus-A null test, in addition to synchronized playback/device changes. It was **not compiled
or run on this Windows machine**. Native macOS and native Arm64 validation remain required. No macOS
compatibility claim is inferred from Windows tests.

The right-zone switch beside the extension name only shows/hides its editor. It is not a deactivation
control; see [the earlier polling validation](windows-polling.md). Pause, host activation callbacks,
extension removal and project close are the relevant lifecycle paths.

## Final installed build

After the final source review, the Release build and all 14 CTest groups passed again (4.01 seconds).
The installed final DLL reports source hash `20e8ad88f7ab`, SHA-256
`7AE2B6D0D25C436A9CA44E551EEBE97AEDD886D892A698D8387AAF302BB58B09`.
The preceding project close released its retained project reference, returned `open: false`, and full Cubase
exit logged `host processing off`, `MCP server stopped` and `watch: stopped` in the same second.
After installing the final DLL and reopening the saved fixture, a complete snapshot again reported 155
entries and 20,000 notes (14.04 seconds from subscription, including startup; maximum background job 29.38 ms).

Two further mixer changes on the final installed build passed and the refreshed snapshot again contained
155 entries / 20,000 notes. The cold first request took 8.87 seconds; the next took 124 ms. Values were
returned to their original pan setting. Evidence: `final-smoke.json` and `final-observe.log`.
