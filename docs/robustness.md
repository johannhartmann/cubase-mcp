# Robustness against Cubase updates

MCP for Cubase drives undocumented Cubase internals, and any Cubase update can move or change them. Pinning
the plug-in to tested builds would not help: it would switch features off on every update, including the
many where nothing relevant changed. So the plug-in does not trust version numbers, slot numbers or addresses.
It **recognizes the code it needs** in whatever Cubase build is running:

1. **Find, don't assume.** Every internal method and function is located at run time by its code. A method
   that moved to another vtable slot is followed there.
2. **Never guess.** Something that cannot be found unambiguously is not called. Only the tools that need it
   fail, with a clear reason; everything else keeps working.
3. **Alternatives before failure.** Fragile paths get a second, more stable route (§5).
4. **Repair with tooling.** When code really changed, regenerating the fingerprint table from the new build
   takes minutes, not an RE session.

## 1. What we depend on (analysed: Cubase 16.0.5.174, macOS arm64)

| Layer | Examples | How it is handled |
|---|---|---|
| Non-virtual functions, data addresses | FolderGroup createTrack, MMacroCommand ctor, command registration, AddTrack undo-name resource | found by code pattern anywhere in `__text`, must match exactly once (§3) |
| Primary vtable slots of internal classes | Binding::Value 29/30/36/37/50–52, VSTVolumeValue 116/118/120/121, UMenuValue 106/111, UCommandMenuItem 34 | found per object by fingerprint, shifts followed via anchors (§2) |
| Field offsets | VstParamValue → plug-in (+0x80) and VST3 index (+0xbc), plug-in → parameter host (+0x5b0) → IEditController (+0x28) | read from the instruction that uses them: code pattern with the offset immediate masked, decoded at run time (§3) |
| Sizes | sizeof MMacroCommand, PAudioPitchCommand, FNPath … | read from every `mov w0,#size; bl operator new; …; bl <constructor>` site (the bl must call code matching the constructor's fingerprint); all sites must agree, otherwise refused |
| Raw field offsets | Cubase's copy of title/units (+0x90/+0xa8, only the fallback) | plausibility-checked; the live suite fails if the fallback is ever used |
| Slots of IID'd Steinberg interfaces | IProjectEdit, IProjectObject2, IMidiEvent, ITrack, IAutomation, IController, IValue2, IActionManager2 | located by code like class methods: fingerprints over the secondary vtables of every implementing class, adjustor thunks followed to the implementation |
| RTTI class names, controller value names, IIDs/CIDs | MFolderTrack, `volume`, `readEnable`, PProjectEdit … | fixed; very stable |
| Behaviour | performEdit needed for audio, readEnable = R button, folder-group creation path | only a render check shows it (§6) |

The ARM64 baseline in `source/abi_fingerprints.inc` comes from 16.0.5.174. It covers 111 virtual
methods and 140 code patterns. To reproduce the additional normalized sequences from the thin
16.0.10.208 image, run `python3 tools/abi/macos/gen_abi_variants.py cubase_arm64 > source/abi_variants.inc`.
The analysis addresses stay in the generator. The resolver searches the loaded code for either
sequence and checks for ambiguity across both. The parameter host load changed register (x20 to x19).
The MIDI expression device moved from +0x4d8 to +0x4e0. Its offset is still decoded at runtime.

The IProject4 tempo and signature getters must be identified together. In 16.0.10 the tempo
getter reads +0x68, identical to the earlier signature getter. The resolver requires one complete
marker/tempo/signature sequence (+0x70/+0x60/+0x68 or +0x78/+0x68/+0x70), including the null
check and interface adjustment. An isolated match could return the wrong track. Missing or
conflicting sequences disable these two getters only.

## 2. Virtual methods: fingerprints and anchors

`tools/abi/macos/gen_abi_fingerprints.py` reads a Cubase executable (RTTI, vtables; `tools/abi/macos/abi_scan.py`) and writes
`source/abi_fingerprints.inc`:

- for every method MCP for Cubase calls, the **normalized fingerprints** of its implementations in *all* classes
  derived from the declaring class (Binding::Value: 241 classes). Normalized means: the instructions up to the
  first `ret`, with PC-relative and call immediates masked (`adrp`, `add`/`ldr` on an adrp page, `b`, `bl`,
  `cbz`, `tbz`, `b.cond`, literal loads), so the same code at another address, or calling functions that
  moved, still matches;
- **anchors**: the slots around them whose fingerprints are unique within ±16 slots in every derived class.

At run time (`source/abi_resolver.cpp`), the first call of a method on an object's vtable:

1. finds the nearest anchors below and above the method's analysed slot, and how far each has shifted;
2. confirms the method's own fingerprint at the slot the anchors predict. This also places methods whose code
   is trivial and shared (`setValue` and `endEdit` are a bare `ret` in many classes), which could not be told
   apart alone;
3. a method with a unique fingerprint is also found on its own within ±16 slots;
4. if the code at the predicted slot differs slightly (similarity ≥ 85 %, e.g. other register allocation) and
   at least two anchors agree on the position, it is accepted as *similar*;
5. otherwise it is *missing*: the call is refused with a clear error.

The result is cached per vtable. `cubase_status` lists every internal used so far: `exact`, `moved` (with
the new slot), `similar` or `missing`.

## 3. Non-virtual functions and data

The same table holds code patterns: the first instructions of each function, and for data the instructions
around the `adrp`/`add` pair that loads it. The resolver scans the main executable's `__text` for the
normalized pattern. It must occur exactly once, otherwise the feature is refused. For data, the address is
decoded from the `adrp`/`add` found. The analysed address is not used, so relinking (every build) does not
matter.

Field offsets work the same way: the pattern covers the code that uses the field, with the offset immediate of
that one load/store/add masked, and the resolver decodes the offset from the instruction it found. A pattern
whose shape is not unique on its own (a small helper) is found through a call (`bl`) in a pattern that is.

## 4. Build identity (informational)

`cubase_status` reports version, `LC_UUID` and architecture, and whether the fingerprints were generated from
this very build. Nothing is switched on or off by it. Bug reports name the build.

## 5. Alternatives for fragile paths

| Feature | Primary path | Alternative (to build) |
|---|---|---|
| Group channel | FolderGroup createTrack (non-virtual functions) | none official: `CreateTracks` accepts only audio tracks, and `IProject4::createTrack("group")` makes a group whose channel the engine never processes (checked) |
| Plug-in parameter names | the plug-in's own VST3 `IEditController::getParameterInfo` (controller confirmed with `queryInterface`) | Cubase's copy of the same ParameterInfo, VstParamValue +0x90/+0xa8 (plausibility-checked); `cubase_status.parameter_names` counts which route was used |
| Volume dB ↔ position | VSTVolumeValue 120/121 | own conversion from the measured fader curve (25856 = 0 dB …) |
| Undo label | AddTrack resource string | any located `String`, or no label |
| Binding setters | primary slots 29/37 + performEdit | IValue2 slot 6 setInt (does set + performEdit; interface vtable) |

## 6. Verification

- `tests/abi_test.cpp` (unit test, no Cubase): builds vtables from the real fingerprints and simulates
  updates. A method is inserted or removed (methods are found at their new slots, trivial ones via anchors).
  Code is replaced (refused). One instruction changes (accepted as similar). A function moves (found) or
  appears twice (refused). A data address is decoded.
- Live regression suite on a scratch project, `python3 tests/live_test.py`: project edits, checked by
  their **audible** result with `analyze_audio` (mute → silence, −6 dB → −26 LUFS, pan, plug-in cut, bypass,
  send to a new group, automation, undo/redo), events (no tool edit taken for the user's), plus the
  `cubase_status` resolution table. Run it on each
  Cubase update, ideally on beta builds.
- Checks that need a second project (it is opened in Cubase by hand, as the suite does not open projects; never
  saved). Last done on 16.0.5.174 with MCP for Cubase `3ec2780` (2026-12-17):
  1. In the first project: a channel with Compressor (Threshold −24 dB), DeEsser, a send at −12 dB to an FX
     track and level −3 dB / pan −20; `capture_mix_setup` saves it; `create_variations` proposes for a part.
  2. In a new empty project: an FX track of the same name and an empty audio track; `apply_mix_setup` with the
     saved setup applies all steps, verified by fresh reads (same plug-in class IDs, the send to that FX track,
     the threshold, level and pan), copies no parts, plans nothing more, and `revert_changes` takes it back
     completely. The first project's proposal is refused there (its revision is bound to the project).
  3. That project closed without saving, back in the first one: the proposal's revision is unchanged, and a change
     set made in the closed project is refused by `revert_changes` with the reason, nothing changed.

## 7. Crash containment

`runGuarded` turns SIGSEGV into an error. Calls only go to code that was positively recognized (§2, §3), so a
changed layout leads to "missing", not to a call into the wrong method. The guard only catches a fault of the
guarded call itself (main thread, guard open); a fault on any other thread at the same moment goes to the handler
that was installed before, so a crash elsewhere in Cubase is still reported as what it is. Jumping out of Cubase code
cannot release a lock that code held. After a caught native fault, only status and diagnostics remain available.
They return `restart_required` until Cubase restarts. Ordinary validation errors do not trip this latch.

A timeout before dispatch cancels the unsent request. After dispatch, inspect the project before retrying.
The listener retries its configured port every ten seconds. During shutdown the extension closes pending sockets,
pumps queued main-thread work and joins workers before unloading. A blocked host operation can delay shutdown.

Nothing a client sends may end Cubase: no exception leaves a thread of the extension (connection threads, the
watcher, the render watch, main-thread jobs), client numbers are checked for being finite and in range before they
reach Cubase, and the HTTP server limits connections, request size, nesting and time
(`tests/robustness_test.py`). The watcher holds a reference on the project it watches, so its change notification
can always be removed from a valid object before the extension is unloaded, whatever happened to the project.

Events ([events.md](events.md)): the change notification comes through the VST3 SDK's documented
`IUpdateHandler`, which Cubase hands out by interface id. If Cubase stopped handing it out, the log says
`watch: cannot register for change notifications`, edits by hand are no longer reported, and everything else
(including the events of tool calls, renders and project switches) keeps working. The transport state is read
through `ITransportDevice3::isRunning`, fingerprinted like every other internal: if it is not found, `diagnostics`
shows the feature `events` as unavailable with that reason, and only the transport events are missing.

## 8. Platforms

macOS: Apple silicon only. Intel Macs no longer matter in practice, so the plug-in is built for arm64 only and
there is no x86-64 table (on an Intel Mac Cubase does not load the plug-in at all, so nothing is guessed there).
Windows uses `windows_resolver.cpp` with one catalog per architecture: `windows_x64_fingerprints.inc` and
`windows_arm64ec_fingerprints.inc` (Cubase for Windows on Arm is an Arm64EC program). Native functions
and resources are found by masked code and RTTI constraints; fields are decoded from matched
instruction operands. Concrete methods follow slot shifts using code and independently unique
neighbours. Declared IID interfaces retain their interface-contract slots. Results are cached,
and ambiguous/missing evidence disables only the dependent operation. No build identity gates calls.

On Arm64EC the operands are bits inside 4-byte instructions. A catalog row names the instruction that holds the
operand and its form (`decode`), and `arm64_operands.h` reads it: `b`/`bl`, `adrp` with the `add`, `ldr` or `str` that uses
the same register, loads and stores, pairs, `add`/`sub` and `movz`. An instruction of another form has no operand.
Only the address bits of branches, pages and their low parts are masked; opcodes and registers stay evidence, and a
match counts only at an instruction boundary. A method that is nothing but a jump matches any other jump, so it is
accepted only with two agreeing neighbours in its table.

`tools/abi/windows/gen_windows_abi.py` generates the catalog for the architecture of a local reference PE: x64 using Capstone,
Arm64EC with the decoder in `windows_abi_arm64ec.py` and the standard library.
`windows_abi_reference.json` contains offline discovery locations only and is never compiled into
the plug-in. Generator caches are bound to their input image and manifest, not used as runtime gates.
Masked operand bytes are normalized before comparing fingerprints, so different jump destinations
cannot make otherwise identical thunks appear unique. Ambiguous class variants are omitted.

`tests/code_evidence_test.cpp` covers moved code and methods, changed field offsets, ambiguous
matches and conflicting anchors. `tests/windows/abi_runtime_test.cpp` exercises the actual resolver
with an unknown build identity, a moved field witness and conflicting layout evidence, plus interface
calls that remain available when another dependency is missing. It runs with the catalog of the architecture it is
built for. `tests/windows/abi_image_test.cpp` checks the resolver against a private mapping of an installed Cubase,
relinked in memory ([windows.md](windows.md)). None of this certifies every future compiler output, and only one
Arm64EC version of Cubase (16.0.10.208) has been available so far. The macOS resolver remains unchanged;
project/tool implementations stay shared. A separate shared fix allows read-only audio-quantization
timing analysis on faded events, reporting `cannot_apply` while preserving the editing guard.

## 9. Status and next steps

Done and verified live in Cubase 16.0.5.174: `cubase_abi.h`, fingerprint generator (checks offline that every
pattern occurs exactly once), run-time resolver for all class-tier methods and all non-virtual functions/data,
`cubase_status` report per method and class, resolver unit test. Patterns carry constraints (the vtable or
string they load), and identical copies (same instructions, same absolute targets, e.g. complete/base-object
constructors) count as one function.

| Next | Content |
|---|---|
| Alternatives | the remaining routes of §5 (volume curve, undo label, setters via IValue2) |
| — | Ask Steinberg for official access to the Project Plugin / project APIs |
