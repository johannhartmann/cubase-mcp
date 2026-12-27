# Review fixes: shared tools and companion

Local Windows verification on Cubase Pro 16.0.10.208 x64. No host-version allowlist,
new framework, release or change to the native resolver was introduced.

## Changes

1. Removed the macOS companion's second Claude Desktop configuration writer.
   Installer and companion use the existing `connect-clients` implementation.
   Manual snippets remain available for custom connections.
2. Replaced the two macOS subprocess implementations with `ProcessRunner`.
   Nonblocking stdin and polled output share a monotonic deadline; a silent pipe,
   a child that never reads input, and delayed process exit cannot bypass it.
   Cleanup terminates the child with a bounded grace period. Tests cover a silent
   child, blocked stdin, stderr/nonzero exit and a completed stdio exchange.
3. Validate nested tool arguments against the existing catalog: required fields,
   unknown fields, types/unions, enums, numeric bounds and array sizes/items.
   Musical constraints remain in their handlers. No schema framework was added.
4. Windows playback uses the native callback event and a marshalled `WAVEHDR`
   structure instead of 3-ms polling and hard-coded pointer offsets. Pause waits
   for resume/shutdown. The small render-WAV reader remains necessary for the
   existing frame-aligned take switching; no general-purpose codec layer was added.
5. Mutation/file policies, native preparation, note-cache behavior and optional
   recovery are registered beside each tool. Removed the separate name-based
   contract and recovery tables. Recovery lookup derives from the tool catalog.
6. Split catalog, access policy, audio/listening, musical analysis/variations and
   delivery into shared translation units. `tools.cpp` decreased from 16,088 to
   7,889 lines. It still owns dispatch, history/recovery and remaining host handlers.
   Plugin and test host consume one CMake module list.
7. macOS connection results have explicit success fields. UI success no longer
   depends on finding words in output, and only claims that HTTP/stdio reach MCP.
   It does not claim that every assistant is configured.
8. Test receipts include runtime/test/build inputs and documentation actually read
   by tests, not unrelated reports or SDK manuals. Only test-relevant environment
   settings enter the fingerprint. Native outputs and toolchain identity remain
   part of receipt validation; CI and live results are never reused.

## Offline and driver checks

- Windows Release plugin and companion builds passed.
- All 15 CTest groups passed, including unknown builds, relocated methods, stdio
  host versions 15/16/17/99 and portable unit, music and timing tests.
- Five profile tests, thirteen live-check helper tests and five interface-registry
  tests passed. Static Windows x64/Arm64EC adapter inventories passed; this is not
  a native Arm64 execution result.
- Installer/companion host discovery accepts an unknown version 99 without treating
  its version number as evidence of supported host interfaces.
- Windows companion offline checks and real audio-driver playback/pause/resume/
  shutdown passed. Paused position stayed constant; measured process CPU was
  0.0 ms over one second. This is a local observation, not a universal CPU bound.
- Mechanical comparison of all 103 tool definitions confirmed preservation of
  schemas, annotations, debug visibility and contract/cache behavior during the
  module split. The later EQ and shorthand schema corrections below are intentional. Public generated documentation matches;
  debug-only tools are absent from the normal live host as expected.

Native macOS compilation and execution were not available on this Windows machine.
The new Swift tests are included by the existing macOS build/CI source globs.

Logs and local evidence: `build/review-eight-live/`, `build/review-fixes-build.log`
and `build/review-final-cmake.log`.

## Live regression observations

The first two runs exposed tests that assumed a new audio channel has no sends.
Cubase can initialize inactive sends to existing FX channels. The assertions now
verify preservation of the actual initial state of unrelated sends. The failures
and detailed before/after evidence remain in `regression.log`, `sidechain.log`
and `regression-second.log`.

The Channel Strip rollback scenario presented Cubase's discard confirmation.
Computer Use confirmed discarding the test module's settings. The live run is
therefore supervised, rather than evidence of fully unattended modal handling.

The third run reached 20 passed groups before strict argument validation rejected
the existing EQ recovery field `_normalized`. The catalog now declares its exact
frequency/gain/Q values as numbers in [0, 1], preserving precise recovery without
allowing arbitrary nested fields. The protocol suite also checks out-of-range
recovery values. The corrected plugin source identity is `568f15cffb09`.

With that build, the focused recovery suite passed both groups, all 89 protocol
assertions passed, and the rebuilt Windows companion reached the live host over
HTTP and stdio (98 public tools).

The next broad run passed 37 groups before the mix-setup fixture expected a send
restore that had never been applied. This was reproduced by running `FX channel`
before `mix_setup`: Cubase initialized the additional probe track with an inactive
send to the earlier FX channel, so applying the recipe correctly reported a slot
conflict. The probe now uses the same empty-send preparation as the other setup
tracks and asserts that both intended changes were applied and verified before
testing partial rollback. The same three-group sequence then passed. Evidence is
in `mix-setup-fx.log` (failure) and `mix-setup-fixed.log` (pass); the assertions were
not weakened to accept a missing restore.

## Schema compatibility follow-up (offline only)

A later live run exposed an outdated assertion for the rejected chord-follow mode
`drums`; the test now expects the central validator's enum diagnostic. Another run
passed five groups before `write_arranger_chain` rejected section-name strings.
Its handler already supported strings alongside `{section, repeats}` objects,
but the schema described only objects. The schema now accepts both forms, including
mixed arrays, while still requiring `section` in objects and rejecting unknown keys.

The catalog was checked against existing handler alternatives and defaults. Further
corrections preserve numeric text in nested MIDI fields, fractional numeric pitches
rounded by the existing parser, controller defaults, Boolean plugin parameter and
automation-ramp values, and variation note/chord defaults and shorthand fields.
Existing track, position, grid, file/object, recipe, slot and nullable alternatives
are covered too. Invalid values do not become valid merely because an old handler
silently defaulted them.

The portable `tool-schema` test compiles the actual catalog and argument validator.
Inert handler definitions are generated from the existing declaration header; no
Cubase implementation is linked or called. All 59 positive/negative compatibility
checks pass against the 100 definitions in the Windows catalog. All 15 CTest groups,
five interface-registry tests and five profile tests pass. Generated tool documentation
was refreshed offline, retaining the three macOS-only debug-tool sections.

The Windows Release build with source identity `3c542dbef36e` succeeded. It has **not**
been installed or tested live. At the user's request, live regression stopped and
was not resumed after these schema changes. The full live suite remains pending;
the currently loaded plugin is the earlier `568f15cffb09` build. Native macOS testing
also remains pending. Logs: `build/review-schema-final-build.log` and
`build/review-schema-ctest.log`; the final CTest rerun passed in 2.09 seconds.
