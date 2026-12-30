# A native settings view for the Cubase MCP project plug-in

## Implementation and design

Use the editor Cubase requests from the plug-in. In [plugin.cpp](../../source/plugin.cpp),
`CubaseMcpPlugin` derives from `SingleComponentEffect` through which it inherits
`EditController::createView`. The SDK default returns null. The project instance now overrides that default on macOS in [settings_editor.mm](../../source/settings_editor.mm). A separate entry in Cubase Preferences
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
   the window and event loop. Windows would need its own HWND child.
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

The native project editor above is still macOS-only. Windows currently exposes
these controls through the companion; a Windows HWND editor is not implemented
or claimed tested here.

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
