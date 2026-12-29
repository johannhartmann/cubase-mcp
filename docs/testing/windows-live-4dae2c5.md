# Windows regression of 4dae2c5

Tested on 2026-12-29 with Cubase Pro 16.0.10.208 x64, MCP 1.0.4 and native source
hash `21e870fe1324`. The installed Release plugin matches the build, SHA-256
`4EE58F1D80AB044144D5EF28BBFF8F2ACA9DDDD95A66FCB7D718F965559B09E4`.
These are test identities, not host compatibility gates. No release was made.

## Build and offline checks

- Release plugin, bridge and portable targets built successfully.
- All 15 CTest groups and 13 additional Python suites passed: quality,
  live_checks, profile, scratch_guard, interface_registry, live_fixture,
  wav_samples, listen_helper, production_skills, song_tool, listening_eval,
  song_pilot and audio_delivery.
- Windows runtime tests passed for unknown build identities, moved methods and
  fields, and missing/ambiguous dependencies. The local image test resolved all
  146 dependencies and 1,922 virtual-method variants, including moved methods.
- Host discovery accepted unknown versions. Static x64 and Arm64EC inventories
  reported no mapping or optional editor gaps. Native Arm execution was not
  tested on this x64 machine.
- Ruff, Actionlint and PSScriptAnalyzer Error checks passed. Shared pre-commit
  checks passed; Ruby/YAML validation was unavailable locally. Actionlint did
  validate the workflows. Compiler warnings remain; this was not a warning-free build.
- The new ZIP and isolated setup passed installation, upgrade, removal and
  desktop-client configuration checks, including preservation of user edits,
  Antigravity registration and all 32 packaged skills.
- The live public-tool contract check passed for 98 tools.

## Live regression and fixture correction

The 77-group factory-instrument run used an empty, unsaved 48 kHz / 120 BPM
project and no Synthesizer V. It passed 72 groups, reported `review_passage`
incomplete because Windows disables debug tools, then failed in `render_contexts`.
The three groups after that failure did not run. Cleanup verified the original
project, tracks, tempo, meter, mixer, locators, cursor and markers (1,095 seconds).

The new sidechain key track inherited eight inactive FX sends from earlier
groups. Cubase correctly refused a ninth send. The shared test now disconnects
those inherited routes on its disposable key before connecting the sidechain;
production routing behavior and compatibility detection are unchanged.

A focused rerun first created eight FX returns and verified that a new audio
track inherited all eight sends. With the correction, all five groups passed:
`import_audio`, `render_contexts`, `compare_structure`, `commands` and
`verified_status` (51 seconds). The compressor key produced -30.2 LUFS in the
full mix and with the key soloed, versus -20 LUFS with the key excluded. Batch
cancellation restored mutes, solos and locators. Both suite and outer fixture
cleanup passed. The 13 offline live-harness tests also passed after the change.

Across these runs, 76 distinct groups passed automatically. This is not a claim
of a single uninterrupted 77-group green run. Passing groups include Windows
range selection, independent send rollback, recording setup, sound audition,
render cancellation, Omnivocal/lyrics and delivery with AAC/MP3 previews.

## Additional review_passage UI test

To cover the remaining user-edit path without enabling Windows debug calls:

1. Create a disposable MIDI track with five simultaneous notes at bar 9, pitches
   40, 47, 52, 55 and 60, each four beats long. Open its Key Editor and select them.
2. Arm `review_passage` for bars 9–13, `analyses: ["harmony"]`, `settle_s: 0.5`.
3. Press Up directly in the Cubase Key Editor through Computer Use.
4. Read the notes, call `review_passage check` with `wait_s: 8`, then read them again.

The pitches changed to 41, 48, 53, 56 and 61. The review returned `state: ready`,
close/open voicing alternatives and a revision. The note reads before and after
the review were identical. The review was disarmed and its track removed.
The automated group still reports its debug-only path as incomplete; this
separate UI observation supplies the additional live evidence.

The opt-in `record_take` and `save_project` groups and the separate large-project
scale suites were not part of this 77-group run. macOS and native Windows Arm
execution require their own runners/workstations.

## Follow-up after rebasing onto 46f5c8e

During the final rebase, main gained the paced channel-format dialog responder
and the `own_change_revert` live group. The resulting build reports source hash
`a416b5201999`, installed plugin SHA-256
`262279D3B75D63C6666F67DD2BDD3FD5919F3EE546A745399706315F14164514`.
It built successfully, passed all 15 CTest groups and 13 live-harness offline
tests, and was loaded after restarting Cubase.

The focused live run of `own_change_revert`, `import_audio`, `stereo_import` and
`render_contexts` passed all four groups in 124 seconds, with zero failures,
zero warnings and verified cleanup. Own edits were undone immediately, after
late host reports, and after 62 seconds without an event listener. Repeated
stereo imports took about 0.5 seconds and needed no manual dialog response.
This targeted follow-up covers the incoming changes; the earlier full run was
not repeated on this new source hash. The default plan now has 78 groups.
