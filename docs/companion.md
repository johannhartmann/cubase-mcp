# Cubase editor and setup utility

The project controls live in MCP for Cubase's editor on Windows and macOS. The companion is an on-demand utility for connecting assistants, installing their skills, checking updates and diagnosing connections. It has no tray or menu-bar surface, does not subscribe to project events and does not poll the project in the background. Closing its last window quits it. Installers do not launch it automatically.

## Editor controls

![Editor access and project controls on macOS](images/project-editor.png)

Open a Cubase project, select the puzzle icon in the right zone and add **MCP for Cubase**. Use its arrow to open the editor in a floating window. Windows and macOS share these controls. Scroll vertically in narrow views.

- **Pause AI** and **Default access** apply across projects.
- **Permissions** manages extra permissions and individual assistant keys. Existing policy entries are preserved.
- **Latest changes** lists the open project's changes. **Take back…** previews recovery before **Take back now**. A changed project, changed records or changed recovery plan requires a fresh review.
- **References** approves a WAV or AIFF for the current project. Its code identifies the exact file revision. Revoke removes that approval.
- **Blind comparison** opens prepared takes without revealing their labels. Take switches share one playback position; loudness matching, seeking and loop boundaries are available. Choosing a take confirms its revision and sends ranking and notes back to the assistant. Labels appear after Cubase confirms the choice.
- The editor uses the system language when opened. It supports English, German, French, Spanish, Italian, Portuguese, Japanese, Simplified Chinese and Russian. Other languages fall back to English.

Audio comparisons play through the operating system's default output, independently of Cubase's transport. Renders must be mono or stereo WAV at the same sample rate. The loop ends at the shortest take. Closing the comparison or editor stops playback.

### Working with the selection

Check the highlighted tracks before asking for a change. For a folder or a group of channels, ask the
assistant to list matching tracks first. Use **Latest changes** to check completed edits if a batch stops.
See [project and mixer workflows](capabilities.md#project-and-mixer-workflows) for examples.

## Setup and diagnosis

Open **MCP for Cubase** from Applications or the Windows Start menu, or use **Settings** / **Troubleshooting** in the editor.

**Assistants** detects supported local clients and connects them with the existing installer scripts, including skills. **Updates** checks GitHub when requested. **Troubleshooting** checks HTTP and the installed stdio bridge and can copy a diagnosis or connection configuration. **Show setup** explains how to activate the extension in Cubase. **Check display name** replaces an old plug-in name in the Cubase preferences.

![Connection checks in the macOS utility](images/companion-diagnosis.png)

The utility is useful while Cubase is closed or the extension is unavailable. It is not required for normal MCP operation: assistants connect directly to the extension.

## Development and verification

The workflow model, file revision checks and streaming playback are shared C++; native Win32 and AppKit views render the forms. Host operations run on bounded server-owned workers, never on the editor's UI thread. Removing the editor or stopping the server releases its work and playback resources.

`ctest` includes shared editor model/workflow tests. Native view harnesses load the actual VST3 and check attachment, lifetime, narrow layouts and system language selection. The macOS harness runs in all nine languages. The Windows harness checks three DPI scales and verifies that old language overrides are ignored.

`scripts/build_companion.sh` builds the macOS utility and its core/connection probes. `scripts/companion_snapshot_check.sh` checks its three pages in all nine languages. On Windows, `scripts/build_companion.ps1` builds the utility; `Cubase MCP.exe --test REPORT` tests isolated layouts and `--live-check REPORT` checks HTTP and stdio against a running Cubase project.
