# Project editor range selection (#107)

Cubase Pro 16.0.5.174, arm64. Addresses below describe the input to the macOS fingerprint generator.
No absolute address is used by get_selection. Only an explicit read asks for the editor range.

## Document and view

PSequencerApplication::activeDocument (0x101810698) enumerates document windows from the
UDesktop singleton. The call at 0x1018106c4 takes the desktop and 0. The loop advances at
0x101810700. Calls at 0x101810718 and 0x1018107bc lead to two small getters. Their field
offsets are decoded through those calls because the getters alone are ambiguous. The window
controller may be an interface subobject. Recover GEditController by RTTI. Ignore unrelated
editors and require the PArrangeController document (0x10178b798) to equal the document
of the current project. Use the existing activeDocument identity check.

EditorAccessor (0x101742b30) reads the editor's viewer at virtual byte offset 0x188 and the
MTimeView selection at 0x3e0. Use the corresponding fingerprinted virtual methods. The selection
provider class ID alone is insufficient to identify the project or the active range.

## Endpoints

Before reading time values Cubase checks the native empty flag (0x1017430a0, slot 28).
Select None clears the count (0x101c5dea4) but keeps the old times. Checking endpoint equality
alone would still return the previous selection.

The range branch at 0x101743c88 calls 0x101742730. It checks the PRangeSelection class name,
gets both endpoints via 0x101c5f184 and 0x101c5f190 and returns two doubles in d0/d1. Cubase
does the conversion from editor context. The caller compares the endpoints to project event
positions (0x101743d50). Reading raw position fields would skip the context conversion.

The MCP response retains the native seconds as start_s and end_s. The project tempo and
signature map formats start and end. A collapsed pair yields null. Missing metadata, a document
mismatch or invalid bounds must leave selection_range unsupported. Never copy a selection to
locators or derive it from event edges. The watcher and summary do not traverse document windows.

## Live evidence

Cubase Pro 16.0.5.174 on macOS arm64, MCP 5a83cea9372b, scratch project at 120 BPM.
Only the #107 cases were exercised. An earlier build returned stale bounds after Select None.

- With no selection the result was empty, tracks was an empty list and selection_range was null.
- On two MIDI tracks use Tool / Range Tool and Edit / Select in Loop, then change locators
  independently to bars 6 and 8 (10 and 14 seconds). The range remained 2.1.1.0 to 3.1.1.0
  (2 to 4 seconds). Repeating with 2.2.1.0 to 3.3.1.0 gave 2.5 to 5 seconds.
  Repeated reads matched. Select None returned null in both cases.
- With the object tool, single and multiple track selections returned distinct IDs despite
  identical track names. Selecting two parts returned no editor range. A focused check-only
  command reported the same project window before and after a read.
- Both test tracks were removed and the original locators, tracks, mixer, markers, tempo,
  meter and cursor were confirmed through MCP. This evidence is limited to macOS arm64.
