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


## Second bottleneck pass (2026-12-26)

- Restore-only records and previews no longer fingerprint the whole project or fetch its tempo map merely to record a mixer change. Undo-bearing records retain their full fingerprint and hand-edit checks. `write_notes` captures just the newly written native objects using the existing note serialization.
- macOS audition polling, choosing takes and reference-file validation hash on workers. A generation prevents an older poll from replacing a newly recorded choice. Windows take selection also hashes on a worker and does not commit after its window was closed.
- `render_contexts` obtains frame counts from validated file metadata. WAV/AIFF decoding uses bounded encoded blocks; it no longer keeps a second complete encoded file in memory. Header seeking/counting uses 64-bit offsets on Windows and macOS.
- Preset-file metadata is indexed for 30 seconds; concurrent searches hold a shared snapshot. Search results are bounded by the requested limit during collection, while totals/facets remain exact for the indexed snapshot. A bounded query cache includes the MediaBay and WAL timestamps. New/changed loose presets can take up to 30 seconds to appear.
- Logging uses a bounded queue and a batching worker. Producers do not wait for disk access; overload produces an explicit dropped-message count. Plugin termination drains and joins the worker before unloading. Rotation checks the actual end position of the file.
- Metadata preparation uses the operation's feature dependencies and necessary validation/recovery dependencies. Composite operations have broader preflight. Status/event/history-only and explicit file-only calls do not prepare unrelated native features. Invalid requests are rejected first; cancellation is checked between dependencies. Individual runtime validation remains version-open and edits are never replayed to discover a dependency.
- Collection capture validates `next` once for the exact local iterator, retains references in one shared vector, and avoids one shared-pointer allocation and repeated resolver validation per item. Native iterators still never survive a UI turn.

### Collection capture limit

The validated host interface currently supplies sequential `first/next`, not an indexed or ranged snapshot API. A very large collection therefore cannot safely be resumed halfway through its reference capture. The optimized capture now aborts at its cooperative time limit, publishes **no partial snapshot**, exposes `watcher.collection_capture.budget_exceeded` and delays retry on that cursor for 30 seconds. A revision change creates a new cursor. Cleanup and individual foreign calls remain non-preemptible. This prevents an arbitrarily long automatic scan but is **not** unrestricted background observation of collections of every size. A validated indexed/range API is still needed for that guarantee.

### Validation

The final Windows Release plug-in and companion build succeeded. All 14 CTest groups passed (3.41 s), including
unknown-build/moved-method checks. Companion offline tests passed for policy round trips, synchronized streamed
playback, revisions, missing/stale takes, blind ranking, recovery identity and English/German views.

Installed source hash: `27a0dead6e6d`; plug-in SHA-256:
`84AAECE8A2EFC7E0CB95F01A992B6816DE568EDD31E2A044C6E930F00CECADB7`.
Live host: Cubase Pro 16.0.10.208, Windows x64, saved `Design-Performance` fixture.

- Full snapshot: 155 entries / 20,000 notes, no collection-budget aborts. Maximum background UI job: 15.93 ms.
- Warm mixer edits: 7.31–10.83 ms. Restore-only preview: 40.38 ms; apply: 68.23 ms. In the preceding fresh-start
  pass, narrowing recovery preflight reduced the first preview from 7.83 s to 58.26 ms.
- Track creation, one-note writing, newly returned note data and undo recovery passed. Test edits were reverted.
- Preset query: 650.65 ms initially, 3.27 ms repeated. Project summary, arranger reading and project save passed;
  save reported `modified: false` afterwards.
- HTTP and stdio both reached the same project and exposed 98 tools.
- The 45 s WM_NULL window-message sample with the companion running recorded 889 samples: p95 0.691 ms,
  p99 1.794 ms, maximum 9.783 ms, no timeouts or samples over 100 ms. The sampler made no MCP calls;
  the companion's normal polling remained active. This measures message dispatch, not audio or frame latency.

An initial attempt immediately after reopening failed with explicit host Tempo/UI-unavailable errors. One mixer
change had completed; its change set was recovered successfully before the repeated run passed. A project name
in status is not sufficient proof that Cubase has completed startup. No fallback tempo was used.

The companion was subsequently reduced to connection/pause, setup/access, change recovery and pending blind
decisions on both platforms. Demo generation, manual A/B capture, archive, waveform/difference playback,
measurement panels and export controls were removed with their code and obsolete tests. Existing user files
were not deleted. Live Computer Use verified the cleaned Windows view and a two-take, two-second silent audition:
play, switch, pause, choose B, rank B>A and send a test note. `audition_takes status` confirmed the exact revision,
ranking and note, then the pending card disappeared. This tests the decision flow, not audible music quality.

Local evidence: `build/design-performance/second-pass.json`, `second-pass-extra.json`,
`second-pass-ui-latency.json`, `companion-check.txt`, `companion-live.txt` and `companion-audition-choice.json`.
Native macOS compilation/playback and native Arm64 validation were not performed on this Windows machine.
The sequential-collection limitation above remains; this is not an unlimited-size observation guarantee.

## Repeating the live scale regression

Run `python3 -u tests/live_scale.py` with MCP for Cubase connected to a new, empty, unsaved project
at 48 kHz, 4/4, 120 BPM. Use a disposable project directory. Allow six seconds of audible playback.
The test uses the same MCP client as the live suite and restores the tracked project state.
It creates 150 simultaneous stereo audio events with separate frequencies and one MIDI part with
20,000 notes. It checks exported channel contributions, including a mute control on track 101,
and measures project and mixer reads, edits and two complete post-mutation watcher snapshots.
The default dense snapshot regression limit is 10 seconds per scan. Set
`MCP_SNAPSHOT_DEADLINE_S` explicitly when calibrating on another host and report the limit used.
These timings include MCP polling and host queue delays. The test measures transport progress and
response times during playback. It cannot detect hardware buffer underruns or predict plug-in CPU load.

For the instrument variant run `python3 -u tests/live_instrument_scale.py` in the same initial
conditions with Retrologue installed and the cursor at the start. Each of 150 instrument tracks
gets a distinct cutoff and 133 or 134 notes. The test reads back every note and parameter,
renders the parallel passage and checks each instrument in its own bar with MCP audio analysis.
It mutes instrument 101 for a control render. Each `setup_ms` line separates the five MCP calls
in track setup. Times include client serialization and server round trips.

### Instrument setup and undo safety

A change set can require multiple independent undo comparisons when restore calls intervene.
Each undoable edit still records its own expected fingerprint. Within a named setup sequence,
unchanged MIDI parts reuse quantized note fields. Writes invalidate the destination track.
Changes to the project identity, set, time map or observed manual edit count invalidate the cache,
as do other editing tools. Live rollback comparisons always read the project afresh.
Channel capture reads recording values directly for the requested IDs and shares the track tree
for batches of up to four mixer, recording and expression-map reads.

The instrument run closes two groups of 75 while all their channels exist, keeping each group
within the 500-record history. The last ten setups must have median add_track under 480 ms
and write_notes under 100 ms. Median total growth from the first ten must stay under 480 ms.
Each group must close in under 120 ms per instrument, including MCP overhead. These limits
were chosen against the measured macOS regression (744, 288, 939 and 267 ms respectively).
The dense snapshot and signal checks still apply to the combined project.

Run the instrument test with just one disposable project open. For repeatable setup
measurements, turn off automatic opening of plug-in editors in the test profile.
Otherwise Cubase can open 150 windows during setup. The script leaves preferences
and windows alone. Closing editors with a general host command between writes would
invalidate the cached undo expectations for all previously written parts.
Keep the editor preference the same for baseline comparisons. A slow instrument
load can fail the total growth budget even when the note and track operations meet
their individual limits.

If the host briefly reports only its main-thread state, the test waits for a verified
project identity before continuing. It never retries an edit.
