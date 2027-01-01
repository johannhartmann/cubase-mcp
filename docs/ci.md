# CI and release checks

Open a pull request against main. The required check waits for all applicable jobs.
Hosted runners use portable tests and the standalone MCP test host. They have no Cubase installation
or access to a maintainer workstation. Only the runner-shortage workflow retries a job automatically,
at most twice, when the runner never acquired the job.

Website-only changes skip native builds on pull requests, pushes to main and in the local pre-push hook.
The shared rule in scripts/ci_paths.py covers site/, docs/images/, .github/ISSUE_TEMPLATE/, README.md
and the pages.yml and website.yml workflows. File checks still run. Pull requests build the guide
when it changes. On main, Pages builds and verifies it before deployment. Mixed changes and unknown
comparisons run the full suite. Tag pushes keep local regression tests. Release verification requires
successful platform jobs for the exact revision.

Pages builds the catalog from `docs/tools.md` and the bundled `SKILL.md` files in the checkout.
The website job renders Windows setup screens from the same source. macOS images in `docs/images` come
from the native editor and utility snapshots in the `test-results` artifact. Changes to tool docs,
skill manifests and Windows setup sources require both the website and product checks.
Release metadata supplies the download URLs, sizes and checksums. The guide checks all eight pages
at desktop and mobile widths and exercises search for the project and mixer tools.

* Linux checks workflows, shell, Python, PowerShell and selected Clang diagnostics, builds portable
  C++17 tests and runs ASan, UBSan and leak detection. The coverage artifact includes Cobertura and
  changed-line coverage. Initial targets of 80%, 85% for media and recovery and 90% for input and
  access checks are advisory. Uninstrumented files are marked separately.
* macOS runs Swift diagnostics, builds the extension, bridge and companion, exercises the MCP test
  host and verifies the unsigned installer in a disposable home. See test-results/results.xml and
  the step summary for per-suite results and durations. Windows x64 and Arm build and test their installers.
* Quality runs ThreadSanitizer and a same-revision retry report nightly or by manual dispatch.
  A successful retry is a signal to investigate. It does not establish a flaky test.
* The compatibility baseline comes from the v1.0.4 test host tools/list with optional tools enabled.
  scripts/contract_check.py removes prose and compares nested schemas, annotations and output contracts.
  policies-v1.0.4.json records the original ToolContract::forTool values and registered recovery handlers.
  The enum numbers follow source/tool_contract.h. Review any baseline change together with the old and
  new behavior, regression tests and migration notes. Keep the behavioral access and recovery tests.

## Live evidence

Use a clean checkout of the same main commit on macOS and Windows. Install the matching
extension. Use a dedicated test account without an access.json file or a default access
override. The access test creates a short-lived policy with random client keys, refuses
an existing policy and removes its policy on exit. Never remove a musician's policy for testing.
Start with a disposable empty 48 kHz, 120 BPM project and the factory instruments including
Retrologue. Disable automatic opening of plug-in windows in the test profile to
avoid opening 150 editors during the instrument benchmark. Build the companion
live test on macOS. Install FFmpeg with AAC, MP3 and Opus
on the Windows test machine. Playback can be audible.

```sh
# macOS
python3 scripts/test_profile.py full --live-only --evidence
# Windows
python scripts/test_profile.py full --build build/win --live-only --evidence
```

During the access test wait for the ACTION prompt, then press Up once in the Key Editor
with the five test notes selected. This verifies the first real edit after resuming
observation. Default pause suspends automatic observation even when a client has a grant
for an explicit export. A client with a key can still wait for another client's render.
For a quick diagnostic, `python scripts/live_evidence.py --windows-read` checks stable
project and selection reads. Publication requires both full profiles.

The full profile runs the standard scenarios, client access, isolated audio prints,
linked edits, comping, project organization, project and musical workflows, repeated
renders, scale and protocol checks. The runtime catalog is compared with successful
calls across the logs. Errors and interrupted streams do not count as coverage.
Set `CUBASE_MCP_LIVE_ROUNDS` to increase the repeated render count above ten.
Use `python tests/live_resilience.py --existing` for repeated exports on a populated
project with a short, audible locator range. It adds no fixtures and checks the
track and mixer state after each export.
Discard the scratch project afterward. Removing tracks can leave unused media in its pool.

At the final ACTION prompt for `--evidence`, close the scratch project and create a
fresh unsaved project under a folder named `cubase-mcp-scratch`. Press Enter, then
open and activate the printed project copy when prompted. Keep the two CPR files
and generated audio together until Cubase is closed. This verifies saving, rejection
of a stale edit, MIDI notes, mixer level and repeated renders from the reopened copy.
Without `--evidence`, the full profile leaves saving to `python tests/live_lifecycle.py`.
Recording real input remains a separate explicit `--only=record_take` operation.

Review the reported optional gaps and the timings in build/live-history.jsonl. After four prior
comparable measurements a slowdown over 10% warns. Two consecutive runs over 20% above the
preceding median flag a regression. Keep history on the same workstation. The full profile
checks cleanup and reads back 150 independent instruments and 20,000 notes.

Copy the macOS evidence.json file to Darwin.json and its Windows counterpart to Windows.json. Review the compact
JSON before submission. Workflow inputs and artifacts are visible to repository readers.
Do not include raw logs or project data.

```sh
gh workflow run evidence.yml --ref main -f mac="$(jq -c . Darwin.json)" -f windows="$(jq -c . Windows.json)"
```

The workflow validates maintainer-supplied results against the commit, source hash, complete
scenario plan and cleanup. These are maintainer reports, not hardware attestations.
Publishing requires the latest successful main push CI and evidence runs for the tagged SHA.
A manual release trial requires main CI and skips publication and the live gate.
The CycloneDX file inventories the bundled native dependencies named in COMPONENTS.txt.
