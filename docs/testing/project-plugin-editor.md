# A native settings view for the MCP for Cubase project plug-in

## Implementation and design

Use the editor Cubase requests from the plug-in. In [plugin.cpp](../../source/plugin.cpp),
`CubaseMcpPlugin` derives from `SingleComponentEffect` through which it inherits
`EditController::createView`. The SDK default returns null. The project instance overrides that default on macOS in [settings_editor.mm](../../source/settings_editor.mm) and on Windows in [settings_editor_win.cpp](../../source/settings_editor_win.cpp). A separate entry in Cubase Preferences
would require a different extension point. We found no public contract for that entry.

1. Override [IEditController::createView](https://github.com/steinbergmedia/vst3_pluginterfaces/blob/master/vst/ivsteditcontroller.h)
   only for the project instance and a non-null name equal by content to
   `Steinberg::Vst::ViewType::kEditor`. Return a fresh reference-counted view for each
   request. Leave the other instance and unknown names returning null.
2. Start from Steinberg's [CPluginView](https://github.com/steinbergmedia/vst3_public_sdk/blob/master/source/common/pluginview.h).
   Implement [IPlugView](https://github.com/steinbergmedia/vst3_pluginterfaces/blob/master/gui/iplugview.h)
   with an Objective-C++ AppKit child view. Accept `kPlatformTypeNSView`, add the
   child to the host parent in `attached`, report its logical size in `getSize`,
   lay it out in `onSize` and detach it and all observers in `removed`. Support
   repeated attach/remove. Release the frame when the host clears it. Use
   `IPlugFrame::resizeView` for plug-in initiated size requests. Let Cubase own
   the window and event loop. Windows uses an HWND child and the public content-scale interface.
3. Optional future extension for a user request outside the editor: query the connected component handler for
   [IComponentHandler2](https://github.com/steinbergmedia/vst3_pluginterfaces/blob/master/vst/ivsteditcontroller.h).
   On the UI thread, `requestOpenEditor(ViewType::kEditor)` asks the host to open
   the editor when possible. Handle an absent interface or refused request.
   Keep the normal host editor button usable independently.
4. Start with connection status, pause and access controls. Reuse the companion's
   per-user settings format and validation. Keep permissions out of project state,
   automation and MCP writes. Keep file operations off the audio thread. Opening
   a second view or closing the first must leave the single server running.

The existing [project registration interfaces](../../source/projectplugin_iface.h)
remain reconstructed. No new private interface, flag change or runtime address
is needed to try the editor. The meaning of `IProjectPlugin2` slot 3 remains unknown.

## Static evidence and limits

Cubase Pro 16.0.10.208 macOS arm64, UUID 2C5710F0-7807-3CD5-B506-02580B49A86F.
Reproduction offsets below refer only to this thin slice, relative to image base
`0x100000000`. They are research notes and must never be called by the plug-in.

```sh
lipo "/Applications/Cubase 16.app/Contents/MacOS/Cubase 16" -thin arm64 -output arm
r2 -q -c 'iz' arm | grep -E 'ProjectPluginEditorView|ProjectPluginWindowFactory|NoEditorInZoneHint'
r2 -n -a arm -b 64 -q -c 'pd 48 @ 0x18a5d88; pd 20 @ 0x189d60c; psz @ 0x33c7442; pd 30 @ 0x1f11eb4' arm
```

- Following Mach-O chained pointers from `ProjectPluginEditorView` RTTI
  (name 0x398aa9c, typeinfo 0x4102160) leads to vtable address point
  0x4101d80. Entry +0x338 leads to 0x18a5d88. The call at 0x18a5e1c
  reaches 0x189d60c. The caller stores the view and branches on null at 0x18a5e40.
- At 0x189d638–0x189d644 the helper passes the string `editor` (0x33c7442)
  in x1 to 0x1f11eb4. At 0x1f11f00 the target is loaded from vtable +0x88.
  The name is restored in x1 before the indirect call at 0x1f11f0c and the
  result is checked for null. This matches the SDK layout for `createView`:
  three FUnknown entries, two IPluginBase entries and twelve earlier
  IEditController entries give slot 17 on this 64-bit target.
- `ProjectPluginWindowFactory` (name 0x398afee) and `NoEditorInZoneHint`
  (reference 0x18abd84) suggest host placement logic. The trace alone cannot
  establish which placements Cubase offers our instance.

## Live validation

On macOS arm64, Cubase Pro 16.0.10.208 displayed the project editor both in the right
zone and as a separate floating window. The zone can provide only 197 logical points
even if the view requests a larger minimum. The standalone SDK harness therefore
checks all nine interface languages at 188, 197, 288 and 416 points in light and dark mode.
It checks row bounds, distinct navigation targets, pause and permission persistence
in an isolated home, resizing and reattachment. Run
`bash tests/settings_editor_test.sh build/editor-shots build` after building the plug-in.
The harness renders the actual VST3 view. Host placement still needs a Cubase check.
The [docked editor](../images/cubase-zone.jpg) and [floating window](../images/cubase-editor.jpg)
were captured in the same empty Cubase project with the final local build. Both links to
the companion were tested, including switching from Assistants to Troubleshooting.
The following images show the standalone editor in a test host without Cubase.

![Light editor](../images/editor.png) ![Dark editor](../images/editor-dark.png)

Repeat on other hosts before claiming compatibility. Host placement is verified separately from the harness.

## Companion and guide acceptance checks

Build with `bash scripts/build_companion.sh build`, then run
`bash scripts/companion_snapshot_check.sh build build/companion-snapshots`.
The app uses simulated data. The test clicks each sidebar button and checks
the selection and width in all nine languages, plus accessible names in English and German. Review the
rendered PNGs for wrapping, contrast and focus. Confirm in Cubase that Settings
opens Assistants and Troubleshooting opens the connection checks.

With the static guide built and Chrome installed, run
`npm ci --ignore-scripts --prefix site/tests` and `npm test --prefix site/tests`.
The browser reads local build output and suppresses installer downloads.

## Windows companion validation

The Windows companion checks below preceded the HWND editor port. The native
editor now shares its status/access model and generated nine-language catalog
with macOS; only native controls, file locking and launch mechanisms differ.

On Windows, build the companion with `scripts/build_companion.ps1` and run
`"Cubase MCP.exe" --test REPORT`. Besides the individual pages, this exercises the
actual settings shell in all nine languages, light and dark themes, at 600 × 270
and 732 × 544 client-area sizes. It clicks all five navigation buttons, checks
their targets and accessible names, checks label widths, reaches the language
selector by scrolling and verifies that the language preference is saved in an
isolated test directory. PNGs are written beside the report.

Live validation on Cubase Pro 16.0.10.208, Windows x64, plugin source hash
`444106d2aeda`:

- The Release plugin, companion and nine-language installer built successfully;
  all 15 CTest groups and the shared catalog's 377-key consistency check passed.
- The original sidebar clipped navigation and language controls when the window
  was reduced to its supported minimum height. Scrolling was unavailable. The
  corrected sidebar was tested at the same live size: language and navigation
  remain reachable. Navigation labels wrap, and the language selector has a
  localized accessible name.
- Switching from the German system language to English persisted across a real
  companion restart. The nine languages and both themes passed the offline
  full-window checks; Russian and Japanese renders were also visually reviewed.
  This does not substitute for native-speaker review of translations.
- GUI connection checks and the companion's `--live-check` agreed over HTTP and
  stdio on the open project and reported 98 tools.
- Pause suspended the observer with a stable UI-job counter (1,208 over one
  second); Resume restored the ready state.
- A MIDI test track created through MCP appeared in the companion's change list.
  Its Take back preview named that track; executing it restored the complete
  original project snapshot. No notes or musical material were added.
- Original language preference and access policy were restored after testing.

Local logs, generated screenshots, installer hashes and before/after project
snapshots are in `build/gui-live/`. No release was triggered. Native Windows ARM
and macOS validation of these changes remains the responsibility of CI; this
Windows x64 run is not evidence of executing either platform locally.

## Windows embedded editor validation

The Windows view uses `IPlugView` with `kPlatformTypeHWND` and
`IPlugViewContentScaleSupport`. It adds no private host dependency or Cubase
version gate. Invalid parent/platform/size requests are rejected. Removing the
view stops its timer and destroys its controls; closing the editor leaves the
server alive. The timer only reads server activity and access settings, and
unchanged state does not trigger a layout or repaint.

The editor and Windows companion acquire the same nonblocking `access.json.lock`
before reading and atomically replacing the current policy. They preserve client
keys and unknown fields. Broken policies disable editor controls. An environment
override disables the default-access selector. These settings are per-user,
not project parameters.

Local validation on Windows x64, Cubase Pro 16.0.10.208, final plugin source hash
`7a5cd1306903`:

- Release plugin, companion and local installer built and installed successfully.
- All 17 CTest groups passed. The added actual-DLL harness tests all nine languages,
  100/150/200% content scales, widths 188/197/288/416, invalid and repeated
  attachments, host destruction, policy locks, malformed JSON, field preservation
  and Tab/Shift-Tab navigation. The shared model has portable tests too.
- The full companion self-test passed, including nine languages, two sizes,
  light/dark settings layouts, the shared policy lock and navigation arguments.
  The generated catalog check verified 377 keys.
- Cubase displayed the native editor in the narrow right zone and in a floating
  window. Closing the floating view restored the docked view and kept MCP alive.
  A drag attempt did not resize Cubase's floating shell; resizes and DPI changes
  were verified through the SDK harness, not claimed as live host resizing.
- Pause changed the live status immediately; observer UI jobs stayed at 3,852 over
  a one-second interval. Resume and the read-only default mode were confirmed by
  server status. The original access policy and language preference were restored.
- Settings launched the companion on Assistants. Troubleshooting switched that
  same running instance to its connection page. Its GUI check and CLI live check
  both reported HTTP + stdio, the open empty project, and 98 tools.
- Changing the companion language from system German to English was picked up by
  the newly opened floating editor and by the docked editor after reattachment.
  The other seven languages passed the native DLL harness; this is not a claim
  of native-speaker translation review.
- Initial live testing exposed missing Tab traversal in Cubase. The view now
  handles both native control Tab messages and VST3 keyboard forwarding, with
  backwards traversal and scrolling to keep the focused control visible. The final
  installed build passed Tab from Pause to Default access in Cubase itself.
  Shift-Tab is verified by the SDK harness; Computer Use did not produce a
  distinct shifted action in Cubase, so live backwards traversal is not claimed.

Evidence and installer logs are under `build/gui-live/editor-*`. The local package
is a development build of the GUI branch, not a new signed release. No release
was triggered. macOS and native Windows ARM execution must be verified by their
own CI runners; these local results are Windows x64 evidence only.


## Embedded workflows and Windows layout (2026-12-30)

The preceding results describe the initial editor. Project workflows now use a
shared C++ model in the embedded editor on both platforms. The setup utility only
contains assistants, updates and diagnostics; it no longer has a tray/menu-bar
project interface or recurring project polling. Installers do not launch it.

Windows follows the macOS visual structure: product logo and status, a pause
switch and access selector, then separate Project and Settings navigation groups.
Controls use measured wrapping and DPI scaling, with readable dark-theme checkbox
labels and native high-contrast rendering.

Local Windows x64 validation with Cubase Pro 16.0.10.208:

- All 18 CTest groups pass, including the nine-language, three-scale native editor
  harness and portable workflow guards for changed projects/records, malformed
  recovery previews, reference revisions and blind choices.
- An empty MIDI track created for the test appeared in Latest changes. The editor
  displayed the recovery preview, applied it on confirmation and showed Reverted.
  A subsequent project overview confirmed the test track was gone.
- A comparison of two silent two-second PCM WAV fixtures opened inside Cubase.
  Play and Pause completed without output errors. Choosing A required confirmation;
  the server accepted the exact revision and only then revealed the fixture names.
  Silence tests the playback path, not audible switching or loudness matching.
- Assistants opened the installed setup utility. Both its on-demand connection
  button and CLI live check reported HTTP + stdio, 98 tools and the open project.
  Closing the utility terminated its process. Installing the development package
  did not launch it.
- The comparison record, choice and generated silent files were removed after the
  test. The empty test project was closed without saving; existing user data and
  access/language preferences were retained.

The final installed Windows plugin reports source hash `3c9c6d7914d4`. The final
live screenshot is `build/gui-live/editor-final-main.png`; a fresh view also
confirmed readable permission checkboxes and correctly rendered native dropdowns.

Local build, CTest, installer and connection logs are in `build/gui-live/editor-*`.
The installed package is a local development build, not a signed release. macOS
layout and native Windows ARM execution are checked separately in CI; this live
run establishes Windows x64 behavior only.

## Native Windows Arm64 and keyboard use (2026-12-30)

Local validation on Windows 11 Arm64 with Cubase Pro 16.0.10.208 (arm64ec) and the
Arm64X plugin:

- The offline tests and the native editor harness pass in the arm64 and the arm64ec
  build.
- The dark layout, the access list (closed and open) and the permissions page
  display correctly in the docked right zone. The access list now uses the dark
  native theme.
- Cubase passes keys to the view through `IPlugView::onKeyDown`. Only text fields
  receive native key messages. Space, Enter, arrows and Escape previously went to
  Cubase, so Space started playback while Pause had the focus.
- After Tab, Space and Enter operate the focused control. Arrows in the open access
  list only preview; Enter saves and Escape restores. Tab, Shift-Tab, Space, arrows
  and Enter were confirmed live, Escape in the harness.
- After a mouse click, Space starts playback in Cubase as usual. Ctrl and Alt
  combinations always stay with Cubase.
- Live use exposed that one failed read of `access.json` was kept until the next
  edit and limited every client to reading. The file is now read again on the next
  call.

The floating window and the setup utility were checked afterwards on the same machine:

- The editor opens as its own window, accepts mouse and keyboard, and returns to the
  right zone when closed. Its scroll bar and the title bars and scroll bars of the
  setup utility follow the dark theme.
- Troubleshooting brings an already open utility in front of Cubase. Moving from
  there to Assistants loads the list. The setup steps recognize connected assistants
  and are checked again when their window is activated and when Cubase starts or quits.
- Without Cubase, the connection check reports that Cubase is closed and replaces the
  previous result. With the test project open it reported HTTP + stdio and 97 tools.
