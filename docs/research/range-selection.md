# Project editor range selection (#107)

The window traversal, active-project identity check, empty-selection handling and
result formatting are shared by macOS and Windows. Native calls and layout evidence
remain specific to each ABI. Only an explicit `get_selection` requests this data;
the watcher does not enumerate editor windows.

## macOS arm64 evidence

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

## Windows x64 evidence (offline)

Reference: the locally installed Cubase Pro 16.0.10.208 x64 executable. Capstone and
the existing PE/RTTI reader were used offline; no Cubase code was executed. The RVAs
below identify the evidence for the generator, not runtime addresses or build gates.

- `UDesktop::firstDocument` at RVA `0x3641530` is called by both activeDocument and
  EditorAccessor. The next-window virtual call in activeDocument is at byte offset
  `0x4a0` in this image. Runtime matching locates the method even if its slot moves.
- `UWindow::controller` (`0x15f6210`) and `GEditController::editor` (`0x36531e0`)
  read fields whose operands are decoded at runtime. RTTI converts interface pointers
  to the corresponding concrete bases before accessing them.
- `PArrangeController::document` is decoded from the load at `0x1d2273a`.
  Its following load reads `PArrangement::project`, independently corroborating the
  document identity. Do not use the PSkinEditController document branch in
  activeDocument: that is a different editor class with a different layout.
- EditorAccessor calls the editor's viewer at virtual byte offset `0x158`, then
  checks for `MTimeView`. The range's selection getter is at `0x3c8`. These correspond
  to slots 43 and 121 here, **not** the macOS slots 49 and 124. Both are located by
  their method bodies and neighboring methods, not by using those numbers directly.
- `PRangeSelection::isEmpty` is slot 27 here, comparing the selection count and
  returning a byte. A cleared selection can retain its endpoints, so the shared
  reader checks this before calling the conversion helper.

Windows does not use Apple's pair-of-doubles return convention. Its native
`PRangeSelection::readTimes` (`0x2e12640`) fills two `Transport::TTime` outputs through
the context conversion at `0x2e137a0`. The extension uses the native seconds
constructor (`0x2b282a0`, unit 1, scale 1) and destructor (`0x2b285e0`). Object size
and value/format/scale offsets are decoded from code. The conversion preserves the
output format; it never substitutes raw endpoint fields or transport locators.
Invalid layouts, unexpected units and incomplete conversions produce an unavailable
range. Temporary native objects are destroyed on success and on C++ error paths.

`tools/abi/windows/windows_abi_reference.json` holds generator inputs only. The generated
x64 catalog contains masked code patterns and RTTI evidence. Per-architecture field
recipes prevent these Windows x64 layouts from becoming Arm64EC assumptions.
The Arm64EC evidence was read separately and is described below.

Offline verification covers actual-image dependency resolution and shifted virtual
methods, unknown build identities, moved/changed field witnesses, missing and
ambiguous evidence, native output-object cleanup, and shared empty/stale/invalid
range handling. The Windows Release build (`af7a64b46794`) and all 15 CTest groups
passed, along with five interface-registry and five test-profile checks. The image
test resolved all 146 code/data/layout dependencies and all 1,922 virtual-method
class variants; all 1,922 methods were found again after shifting their slots.
The seven new field recipes also passed synthetic moved-layout, missing-evidence
and conflicting-evidence checks under an unknown build identity. The static adapter
inventory has no x64 gaps.

Logs for the offline port are in `build/range-*.log`.

## Windows x64 live verification

Cubase Pro 16.0.10.208, extension source hash `d266e6b9e924`, was tested on
2026-12-28 in an empty scratch project. The shared selection scenario now checks
the advertised range capability instead of limiting the test to macOS arm64.

- An editor range at bars 2–3 stayed at 2–4 seconds after the locators moved to
  bars 6–8 (10–14 seconds).
- Repeated reads preserved the range, track selection and separate locators.
- Select None returned `selection_range: null`, without stale endpoints or an
  unsupported-range flag.
- Duplicate track names, part and note selection, and targeted note edits also
  passed. The test restored tracks, mixer, markers, tempo, meter, locators and
  cursor. The focused run passed all three groups (import, selection, recording
  setup), with no failures or warnings.

The log is `build/quality-live/recording-selection.log`. This is Windows x64
evidence; the Arm64EC evidence follows.

## Windows Arm64EC evidence

Reference: the Arm64EC executable of Cubase Pro 16.0.10.208. Every place was found in its Arm code; no
address or offset was taken over from x64. The RVAs identify the evidence for the generator, as above.

- activeDocument (`0xf37298`) calls `UDesktop::firstDocument` (`0x2b5ec88`) and steps to the next window through
  virtual byte offset `0x4a0` (`UWindow::nextDocument`, `0x2b0ac18`, slot 148). The two getters it calls read
  `UWindow::controller` (`0x48`) and `GEditController::editor` (`0x2a8`).
- `PArrangeController::document` is the load at `0xf1d228`. The load after it reads `PArrangement::project`.
- EditorAccessor (`0xeeb0c8` to `0xeeb29c`) calls the editor's viewer at `0x158` (`0x2b73cb8`, slot 43), checks for
  `MTimeView`, gets the selection at `0x3c8` (`0x21dd7f0`, slot 121) and asks `PRangeSelection::isEmpty` at `0xd8`
  (`0x72ac70`, slot 27).
- At `0xeeba38` Cubase checks for `PRangeSelection`, constructs two `Transport::TTime` objects (`0x1ecfae0`), calls
  `PRangeSelection::readTimes` (`0x220edf8`), reads the value at `0x10` and destroys both (`0x1ecfe50`).
  `readTimes` converts the two endpoints through the context conversion at `0x2210210`.
- The size of `TTime` and its value, format and scale offsets are decoded from code (`0x1ed03dc`, `0x1ecfb20`,
  `0x1ecfb24`, `0x1ecfb28`).

The slots and offsets equal those of x64 in this version. They are still decoded from the Arm code at run time.

All 146 dependencies and 1,922 class variants of the virtual methods resolve in the actual image, and the image
test passes with moved functions and with changed or ambiguous evidence. The abi_runtime CTest runs the
same checks for the new fields as on x64. The static adapter inventory has no gaps on either architecture.

### Live evidence on Arm64EC (2026-12-27)

Cubase Pro 16.0.10.208 on Windows 11 on Arm64, development build, disposable projects. Ranges were
drawn with the Range Selection tool and compared with the start and end that Cubase's info line shows.

- Without a selection, after clearing a range, and with only a MIDI part selected, `selection_range` was null. The
  selected part was still reported.
- A range over two tracks read 9.1.1.0 to 13.1.1.0 (16 to 24 s), twice the same, with the locators elsewhere. A
  second one read 20.1.1.0 to 26.1.1.0 (38 to 50 s).
- With a tempo change from 120 to 90 BPM at bar 11, bars 9 to 13 read 16 to 25.3333 s, as calculated.
- With snap off, a range read 15.4.2.24 to 19.4.2.24, equal to the info line to the tick.
- With two open projects each one returned its own range while it was active and in front. With the inactive
  project in front, `selection_range` was unsupported with that reason.
- After a restart of Cubase the first read without a selection was null, and a new range read 11.1.1.0 to
  17.1.1.0 (20 to 32 s).

Not checked: other Cubase versions and editions on Arm64.
