# Releasing

Releases are built by GitHub Actions ([.github/workflows/release.yml](../.github/workflows/release.yml)) from a
version tag. Every product change on `main` runs the same build, the tests that need no Cubase and the packaging
([ci.yml](../.github/workflows/ci.yml)); the files are attached to the run as an artifact.

## Steps

1. Set the version in `project(CubaseMCP VERSION x.y.z)` in `CMakeLists.txt` and build. It is the only place: the
   extension, the bridge, `serverInfo`, the bundle's `Info.plist`, the `.mcpb` manifest and `server.json` take it
   from there. The live checks below then test the candidate exactly as it will be released.
2. Install that build and run the checks that need Cubase, on macOS arm64, Windows x64 and Windows Arm with Cubase and an empty scratch project
   open: `python3 tests/live_test.py` and `python3 tests/protocol_test.py http://127.0.0.1:7720/mcp`. Keep each platform's scenario totals, skipped capabilities, source hash and cleanup result.
   Run the Windows probes and delivery checks in [windows.md](windows.md) on the matching architecture.
   Missing mandatory scenarios or a failed cleanup block verification. Use --require-all to enforce
   optional capabilities on a provisioned test machine. Record the
   pair in `kVerified` (`source/verified_builds.h`: Cubase build and edition, version, commit, date, suite and result) and in
   the table in [compatibility.md](compatibility.md); `scripts/check_compat_table.py` checks that both agree.
3. Add a section `## [x.y.z] - date` to `CHANGELOG.md`; it becomes the release notes, after
   [release-install.md](release-install.md).
4. Regenerate `docs/tools.md` if tools changed (`scripts/gen_tool_docs.py`, see
   [CONTRIBUTING.md](../CONTRIBUTING.md#changing-tools)).
5. Before the first signed release, and when packaging changed: run the workflow by hand (Actions > Release > Run
   workflow, or `gh workflow run release.yml`). It builds, signs and notarizes exactly as a release would but
   publishes nothing; its artifact `trial-release` holds the files. On a Mac without MCP for Cubase (a clean macOS user
   account will do), download `CubaseMCP-macos-arm64.pkg` from it with a browser and check:
   - `spctl --assess --type install -vv CubaseMCP-macos-arm64.pkg` says `accepted`, `source=Notarized Developer ID`
   - double-click installs it without a Gatekeeper warning
   - Cubase lists and activates **MCP for Cubase**, and a client connected to `http://127.0.0.1:7720/mcp` (docs/clients.md) gets an answer when asked for the project overview
   - after `install.sh` for that user first, the `.pkg` leaves one extension (`ls ~/Library/Audio/Plug-Ins/VST3`
     shows no `CubaseMCP.vst3`) and the per-user bridge path still runs (`… cubase-mcp-stdio --version`)
6. Merge the changes by pull request and wait for CI on the resulting main commit.
   Submit the [macOS live report](ci.md#live-evidence) for this exact revision. Windows testing requires no upload.
   After both workflows succeed, tag that commit from an up-to-date main checkout.

   ```bash
   git tag -a vx.y.z -m "MCP for Cubase x.y.z"
   ```

   ```bash
   git push origin vx.y.z
   ```

7. When the release is out, fill the plugin repository
   ([cubase-mcp-plugin](https://github.com/johannhartmann/cubase-mcp-plugin)) from the same commit:

   ```bash
   scripts/publish_plugin.sh
   ```

   It builds the package, shows what changes there, and pushes one commit and the tag `vx.y.z`. It runs with your own
   GitHub login; the workflow cannot do it, because its token reaches only this repository.

The workflow checks that the tag matches the version and that the changelog has the section (a mismatch stops it
before anything is published), builds, runs the tests (`scripts/ci_tests.sh`), packages
(`scripts/package_release.sh`), checks the files (`scripts/verify_release.sh`: checksums, zip contents, signatures,
versions of bundle, bridge, `.mcpb` and `server.json`, the `.mcpb` checksum in `server.json`; in the `.pkg` no
relocated bundle, no version check so an older release installs over a newer one, the `postinstall`) and creates the
GitHub release.

- **With the signing secrets** (below) the files are signed and notarized; a rejected notarization stops the
  release. After the GitHub release exists, the job `mcp-registry` downloads the published `.mcpb`, compares it
  with the checksum in `server.json` and lists the version in the [MCP Registry](https://registry.modelcontextprotocol.io)
  (authenticated by the repository's GitHub OIDC token, no secret needed).
- Missing signing credentials stop publication. The release includes a CycloneDX inventory
  and provenance for the files listed in SHA256SUMS. Verify a download with
  `gh attestation verify FILE -R johannhartmann/cubase-mcp`.

Every CI run and release keeps the test logs as the artifact `test-results`. The tests that need Cubase are not
part of CI; see [CONTRIBUTING.md](../CONTRIBUTING.md#tests-that-need-cubase).

To check packaged files locally: `scripts/package_release.sh && scripts/verify_release.sh` (add `--signed` for a
signed build).

## Release files

| File | Built by | Used by |
|---|---|---|
| `CubaseMCP-macos-arm64.zip` | `package_release.sh` | `install.sh`, manual installs |
| `install.sh` | copy of `packaging/install.sh` | `curl … | bash` (always the latest release) |
| `cubase-mcp.mcpb` | `packaging/mcpb/manifest.json.in` + bridge | Claude Desktop and other MCPB clients |
| `cubase-mcp-plugin.zip` | `build_plugin.py` from `.agents/skills`, `packaging/plugin`, `packaging/icons/icon.png` and `docs/images/logo/E4-white.svg` | the plugin repository has the same files (`publish_plugin.sh`) |
| `server.json` | `packaging/server.json.in` + the `.mcpb` checksum | MCP Registry |
| `CubaseMCP-macos-arm64.pkg` | only with a Developer ID Installer certificate (`UNSIGNED_PKG=1`: unsigned, for tests) | installs for all users in `/Library`. A distribution package (`productbuild`) of two components: `core` (extension, bridge, license texts; required) and `companion` (the setup utility; selected by default, can be deselected under Customize). Each runs its own copy of `postinstall` (`packaging/pkg-scripts`) for its part: per-user copies of the installing user go to the Trash |
| `SHA256SUMS` | | `install.sh` verifies the zip against it |

The asset names carry no version, so `releases/latest/download/<name>` always points at the newest release.

## Signing and notarization

Without a Developer ID the files keep the ad-hoc signature of the build. That works with `install.sh`: `curl` does
not quarantine what it downloads. A zip downloaded with a browser and unpacked by hand is quarantined, and macOS
then refuses to load the plug-in until it is notarized.

With an Apple Developer account:

1. Create the certificates **Developer ID Application** (code) and, for the `.pkg`, **Developer ID Installer**
   (Xcode → Settings → Accounts → Manage Certificates, or developer.apple.com → Certificates).
2. Export both with their private keys from Keychain Access as one `.p12` file with a password.
3. Create an App Store Connect API key for notarization (App Store Connect → Users and Access → Integrations →
   Team Keys, role Developer) and download the `.p8` file.
4. Add the repository secrets (Settings → Secrets and variables → Actions):

   | Secret | Value |
   |---|---|
   | `MACOS_CERTIFICATE_P12` | `base64 -i certs.p12` |
   | `MACOS_CERTIFICATE_PASSWORD` | the `.p12` password |
   | `NOTARY_KEY_P8` | `base64 -i AuthKey_XXXX.p8` |
   | `NOTARY_KEY_ID` | the key id |
   | `NOTARY_ISSUER` | the issuer id (UUID above the key list) |

From then on the release workflow signs the bridge and the extension with the hardened runtime, notarizes them,
staples the ticket to the extension, and builds, signs and notarizes the `.pkg` (`REQUIRE_NOTARIZATION=1`: a
missing certificate or a notarization Apple does not accept fails the release).

To sign locally instead, with the certificates in the login keychain:

```bash
xcrun notarytool store-credentials cubase-mcp-notary --key AuthKey_XXXX.p8 --key-id KEYID --issuer ISSUER
```

```bash
CODESIGN_IDENTITY="Developer ID Application: NAME (TEAMID)" INSTALLER_IDENTITY="Developer ID Installer: NAME (TEAMID)" NOTARY_PROFILE=cubase-mcp-notary scripts/package_release.sh
```

Check a signed build:

```bash
spctl --assess --type install -vv dist/CubaseMCP-macos-arm64.pkg
```

```bash
codesign --verify --deep --strict -vv build/VST3/Release/CubaseMCP.vst3
```
