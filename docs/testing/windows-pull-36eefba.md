# Windows live check of 36eefba

Follow-up fixes and retests: [windows-pull-fixes.md](windows-pull-fixes.md).

Tested locally on 2026-12-26 with Cubase Pro 16.0.10.208 x64 and MCP 1.0.3.
The loaded plugin reported source hash `aede45eccefa`. Its installed SHA-256
matched the newly built DLL:
`BA336B0E11D93CBCB2D783F9DB1CA2F9C64E302701521D33FDEDE07162B2535F`.
These are test identities, not compatibility gates. No product source changes
were made during this check. This was a targeted check, not the full live suite.

## Result

Not fully green. The updated functions largely passed, but the import scale
test failed twice, a cleanup operation required manual confirmation, and the
targeted suite observed an unexpected user-attributed change. No A/B run of
the previous binary was performed, so these findings do not establish which
were introduced by this commit.

## Import scale test

Ran the unchanged `python -X utf8 -u tests/live_scale.py` in a newly created,
unsaved, empty 48 kHz / 120 BPM / 4/4 project, then repeated after cleanup.

- Both runs failed during `import_audio` with
  `background read deferred: resolver busy`.
- After failure, the projects held 55 and 47 `LiveScale_` tracks respectively.
  The last track in each run already contained an audio part despite the failed
  call; blindly retrying that mutation could therefore duplicate an import.
  The planned 150-track audio export and subsequent MIDI stage were not reached.
- Cleanup immediately accessed `cubase_status.project.id`, but that response
  lacked the key, causing `KeyError: 'id'`. A later independent status read
  confirmed the same project was still open.
- `TemporaryDirectory` then attempted to delete source WAVs still held by
  Cubase and raised Windows error 32, masking the earlier failures.
- Subsequent identity-checked cleanup removed only the test tracks. After
  closing that scratch project, both recorded temporary directories were removed.

Evidence: `build/pull-live-36eefba/scale.log`, `scale-retry.log`,
`scale-failure.json`, and `scale-retry-failure.json`.

## Targeted function regression

Command:

```text
python -X utf8 -u tests/live_test.py --only=locator_ramp,project_summary,music,automation_write_switch,gestures,send_plugin_lanes,quantize_audio,lyrics,review_passage
```

The runner selected 12 groups including dependencies: 11 passed and one was
incomplete. Eight repeated tempo-ramp rollbacks, preservation of a later locator
edit, summary/selection agreement, the empty harmony range, automation-write
disarming, send/plugin automation, gestures, audio quantization, and tempo-map
refresh between undo blocks passed.

The following limitations prevent calling this a clean unattended pass:

- `automation_cleanup` blocked on Cubase's MorphFilter discard dialog despite
  `set_insert(..., plugin=None, discard=True)`. Computer Use confirmed removal
  of that test plugin; the remaining cleanup assertions then passed.
- The final event assertion found a `project.edited` event attributed to `user`
  at `2026-12-26T14:37:50.570Z`, with an observation-gap summary. Its cause has
  not been isolated; this run included preceding scale-test cleanup and later
  manual handling of the discard dialog.
- `review_passage` correctly ignored the assistant's own edits, delivered no
  review, and disarmed successfully. Its simulated-user ready path was skipped
  because raw debug tools are disabled on Windows. The runner correctly treated
  the explicitly requested but incomplete group as an additional failure.

Runner result: two aggregate failures, zero warnings, 204 seconds. All eight
cleanup comparisons passed: project identity, tracks, tempo, meter, mixer,
locators, cursor position and markers. All 212 used native dependencies resolved
(152 code-resolved and 60 interface methods).

Evidence: `build/pull-live-36eefba/targeted.log` and `targeted-final.json`.

## Separate dense-project check

Reopened the existing disposable `Design-Performance` project with 155 tracks
and 20,000 MIDI notes. Compared summary selection with an independent selection
read, changed and restored one pan control, and waited for two complete
post-mutation snapshots with matching track/note counts.

| Check | Result |
| --- | --- |
| Complete snapshot after first mutation | 0.986 s |
| Complete snapshot after restoration | 1.104 s |
| `cubase_status`, 10 calls | median 19.99 ms, maximum 25.50 ms |
| Single-channel `get_mixer`, 10 calls | median 5.14 ms, maximum 5.51 ms |
| `project_summary`, 10 calls | median 94.91 ms, maximum 109.61 ms |
| Summary selection agrees with independent read | Passed |
| Pan and project content restored | Passed |

These are MCP response and snapshot timings, not measured mouse/keyboard UI
latency or hardware audio-underrun measurements. The earlier saved project and
plugin were backed up before restarting Cubase. The new local build remains
installed, with `Design-Performance` open. No release or Git push was performed.

Evidence: `build/pull-live-36eefba/dense-check.py`, `dense.log`, `dense.json`,
`initial.json`, and `final.json`.
