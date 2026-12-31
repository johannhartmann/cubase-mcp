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
3. Keep permissions, recent changes, reference approvals, blind comparisons and language selection
   in the editor. Settings and Troubleshooting open the setup utility. Keep per-user policy outside
   project state and file operations off the audio thread. Closing a view leaves the server running.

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

## Editor validation

Run the native view harness on each target architecture. On macOS use
`bash tests/settings_editor_test.sh build/editor-shots build` after building the plug-in.
The [editor capture](../images/project-editor.png) shows the native view in the test host.
Windows checks the HWND child and scaling in [settings_editor_test.cpp](../../tests/windows/settings_editor_test.cpp).
The shared offline suite checks editor state and workflows.

For a live check, open an empty project and activate **MCP for Cubase**. Verify the following on each platform.

1. Open the docked view, switch to a floating window and return. Test scrolling and keyboard navigation at narrow widths.
2. Check that the selected language persists after reopening both editor and setup. Check all nine languages in the harness.
3. Pause access, verify that diagnostics still respond and restore the original permissions.
4. Review an assistant edit in **Latest changes** and preview its recovery. Verify that changing the project invalidates a stale plan.
5. Approve a temporary reference, check the exact file revision and revoke it. Compare two takes and check that labels stay hidden until the musician chooses.
6. Open **Settings** and **Troubleshooting** from the editor. Check HTTP and stdio against the same project.
   Closing the utility must leave the extension running. Closing the editor must stop comparison playback.

See the [user guide](../companion.md) for the controls and the [Windows checks](../windows.md#live-checks-with-cubase-16)
for the scratch-project workflow.
