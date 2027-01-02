# Cubase 16 internals used by MCP for Cubase

This reference describes how MCP for Cubase calls interfaces in Cubase Pro **16.0.5.174** on macOS (arm64).
We identified the required calling conventions and object layouts through live inspection with
`debug_inspect` and static analysis, including disassembly and targeted decompilation with radare2
and r2ghidra. The [research guide](research/README.md) describes the scope and tools.
Public VST3 interfaces include FUnknown, IUpdateHandler, IDependent and IEditController.
See [SDK integration](sdk-integration.md) and the [interface index](interface-index.md). Vtable slots, offsets and addresses can change with any Cubase update.

For the public VST3 editor path traced in 16.0.10, see [native project plug-in settings](testing/project-plugin-editor.md).

Addresses are static addresses of the arm64 slice of the `Cubase 16` executable (image base 0x100000000), or
offsets in the named bundle. The live address is the static address plus the ASLR slide of the session.
**Slot numbers** count vtable entries; slots 0–2 are `queryInterface`, `addRef`, `release`.

Status marks: **verified** = exercised live in Cubase and checked in the UI or by reading back;
**static** = from disassembly only.

---

## 1. Getting in: the project plug-in host

Cubase 16 hosts *project plug-ins* (the extensions in the right zone, used by Celemony Tonalic and Waves
Illugen). A VST3 class with the category **`"Project Plugin Audio Class"`** is listed there. When the user
activates it, Cubase loads it at every start.

The context passed to `IPluginBase::initialize` (a `Steinberg::InterfaceProvider`) provides two entry points:

| Interface | IID | Use |
|---|---|---|
| `IProjectPluginHost` | `575879F1-B270-48BF-821D-BE119CD3835F` | JSON requests to `projectplugin.bundle` (section 2) — verified |
| `IHostClasses` | `EEC89683-80DB-4336-9177-273E138A763B` | Creates Cubase's internal objects (section 3) — verified |

Interfaces of the plug-in side (declared in `source/projectplugin_iface.h`):

| Interface | IID | Notes |
|---|---|---|
| `IProjectPlugin` | `7352BE70-C2C6-4F31-96D1-5C588BBBBAE7` | [3] `void`, Cubase's own `AXtFlowPlugin` leaves it empty |
| `IProjectPlugin2` | `1BCAC41C-0F03-46AE-A4A9-29B2AA9B925A` | [3] `int32` flag that Cubase stores per plug-in |
| `IProjectPluginRequestCallback` | (called directly, no QI) | [3] `started(id)`, [4] `finished(id, const char* const& json)`, [5] `failed(id)` |

`ProjectPluginHost::request` (0x10189e56c) queries `IProjectPluginService` (`E20B81BA-5D39-4949-9C8E-E9693872DEF6`)
on `projectplugin.bundle`, copies the JSON and returns a request id. The answer arrives asynchronously on the
main thread through the callback.

**Callback lifetime (verified, caused a crash before it was understood):** Cubase releases the callback object
some time *after* `finished` — the request record's destructor (0x10189f96c) calls `release`. The callback
must be truly reference counted and delete itself at zero.

## 2. The JSON service (`projectplugin.bundle`)

Every request has `command` and `payload_version` (`^\d{4}\.\d{2}\.\d{2}$`; the bundle's build date
`"2026.10.01"` works). Answers carry `response_name`, `response_status` (`Success` / `Failure`) and for some
commands `response_action`. All times are **seconds**.

| `command` | Working request | Answer and notes (verified) |
|---|---|---|
| `CreateTracks` | `{"tracks":[{"type":"Audio","name":"X","clips":[{"type":"Audio","file_path":"/abs.wav","start_time":8.0,"length":1.0,"name":"Sine"}]}]}` | Creates tracks without a dialog. Track `type` is `Audio` only (`MIDI` silently makes an audio track; `folderGroup` is refused: projectplugin uses "folder"/"folderGroup" only to search folders for the chord track). Clips need `"type":"Audio"`, a numeric `start_time` and a `length` (otherwise the event has length 0); `auto_convert` makes the request fail. |
| `ExportMix` | `{"file_type":"WAV","range":{"mode":"Seconds","start_time":7,"duration":3}}` | Renders the mix to `<project>/MixDown/audiopreview.wav` (then `-01`, `-02` …); answer has `file_path`, `file_type`, `file_length`. The service renders WAV. For AIFF, MCP writes big-endian 24-bit PCM from that render before publishing it. `range.mode` is `Seconds` or `Locators`. A `file_path` in the request is ignored, so MCP for Cubase moves each render to `~/Library/Caches/cubase-mcp/renders` (newest 50 kept). The file is written as the render runs (header first), and Cubase shows a modal progress dialog ("Audio-Export durchführen") with a cancel button; a cancelled export still answers `Success` with the `file_path`, but the file is gone. The handler class is `Steinberg::Export::Audio::ProgressUIHandler` (a `ProgressDialogStrategy`); its progress update checks a flag behind the dialog object and notifies `AudioEngine::IProgress` listeners, which stop the export. MCP for Cubase cancels through the dialog's button (see architecture, Threading). |
| `Locators` | `{"action":"Get"}`, `{"action":"Set","left_locator_time":7,"right_locator_time":10}` | `action` is required. The answer to `Set` shows the old values; read with `Get` afterwards. |
| `Transport` | `{"action":"Start","state":true}` | `action`: `Start`, `Stop`, `Record`, `Cycle`; `state` (bool) is required. |
| `GetMusicalTrack` | `{"type":"Tempo","range":{"mode":"Seconds","start_time":0,"duration":30}}` | `type`: `Tempo`, `Key Signature`, `Chord`, `Bar Signature`. Answer `track[].events[]` with `start_time` and type-specific fields (`tempo`; `numerator`/`denominator` as strings; chord and key fields). |

Request classes (RTTI): `CreateTracksRequest`, `MixExportRequest`, `TransportRequest`, `LocatorsRequest`,
`GetMusicalTrackRequest`; the parser is at bundle offset 0x11230.

## 3. Host classes

`IHostClasses` has one method: slot 3 `tresult createInstance(const TUID cid, FUnknown** obj)`. It looks the
cid up in a global hash table. The [observations](../interfaces/evidence/observations.json)
record the host class associated with each ID where known. Some class IDs also appear as interface IIDs. For example, asking for
`IProjectEdit` yields a `PProjectEdit`.

| cid | Class | Notes |
|---|---|---|
| `3D7C2813-8ABF-4AAE-A23A-11BF37214C36` | `MProject` | **Singleton.** Returns `IProjectInformation` (at +16). |
| `3F322518-90F4-462A-B9E9-535C454C265E` | `PProjectEdit` | New edit transaction (`IProjectEdit2`). |
| `127806AF-826D-4B67-BB4E-6A0748E32BC3` | `MMidiPartEvent` | New MIDI part (returns `IMidiPart`). |
| `838CF1B8-1800-4443-8CA7-96B53B9E1238` | `MMidiNote` | New note (returns `IMidiEvent`, at +64). |
| `762F3F61-11D1-4115-92F9-7AC6F239460F` | `GCommandManager` | Singleton; returns `IActionManager2`. |
| `6B73C0E8-5531-44F3-A9BB-4038949E9F95` | `MAudioPartEvent` | Audio part (not used yet). |
| `C0227FE4-0BEB-4AF2-950C-1B813D20E779` | `SelectionProvider` | `ISelectionProvider` (not used; sends no change notification). |
| `F5246D56-86544D60-B026AFB5-7B697B37` | `Steinberg::UpdateHandler` | `IUpdateHandler` (also `IUpdateManager`): change notifications, see [section 6b](#6b-change-notifications--verified). |
| `D9014178-1B1A-4C99-961F-84B8035F8E09` | `PTrackCreator` | `ITrackCreator` (not used yet). |

Cubase initializes global `FUID` objects at startup. The [interface index](interface-index.md#historical-observations)
maps them to interface names.

> **Warning.** On a *primary* vtable, slots 4 and 5 are the destructors. Calling them on the `MProject`
> singleton deletes it and crashes Cubase. `debug_inspect` refuses primary slots 2/4/5 unless `force` is set.

## 4. The project tree

### IProjectInformation (MProject +16) — verified

| Slot | Function |
|---|---|
| 3 | number of open projects |
| 4 | `getProject(int index)` → `IProject4` |
| 5 | **active project** → `IProject4` (field +0xe0, `MRoot` + 0x98) |
| 6/7 | add/remove listener |

### MRoot (the project)

`MRoot` has `IProjectObject2` at +40 and `IProject4` at +152.

`IProject4`:

| Slot | Function | Status |
|---|---|---|
| 16 | `getEditContext(event or null)` → the `IProjectContext` of an `MEditContext`. `null` = root (track list); a track = its event list; a part = its content | verified |
| 17 | `createTrack(const char* type)` → new track, not yet inserted. Types: `"midi"`, `"audio"`, `"instrument"`, `"folder"`, `"group"`, `"sampler"`, `"marker"`, `"folderGroup"` | verified for midi |
| 7 | project sample rate in Hz (float) | checked at runtime |
| 3/4, 9, 11–15 | length, path, pool, marker/tempo/signature tracks | static |
| 19/20 | add/remove listener | static |

### IProjectObject / IProjectObject2 (at +40 on tracks, parts, notes) — verified

IIDs `7A6F999F-BDBC-4BCC-AC40-3DABACE8A171` and `744BD8D2-5042-4DB1-B182-EE9103928774` resolve to the same
sub-object.

| Slot | Function |
|---|---|
| 10 | name as `const char16_t*` (**tracks only**; on parts it returns garbage) |
| 11 | `setName(ctx, const char16_t*, edit)` |
| 12 | is selected; 13, 16–19 other flags |
| 14 / 15 | `isMuted()` / `setMuted(ctx, bool, edit)` (an `MMuteCommand` in the edit; parts and audio events) |
| 20 / 21 | `getStart(ctx)` / `setStart(ctx, double seconds, edit)` |
| 22 | `getLength(ctx)` |
| 24 / 25 | `getEnd(ctx)` / `setEnd(ctx, double seconds, edit)` |
| 26 / 27 | audio events: clip offset `get(ctx)` / `set(ctx, double seconds, edit)` — the engine follows only when set through an edit (directly, the value changes but playback does not) |
| 28 | `getChildren()` → `IProjectIterator` (caller releases it) |
| 29 | parent |

Setters write directly when `edit` is null and create an undo step when `edit` is an `IProjectEdit`.

### IProjectIterator — verified

Slot 5 `first()`, slot 3 `next()` (returns the current object, then advances; null at the end), slot 4
`isDone()`, slot 8 `at(int index)`. Loop: `first(); while ((o = next())) …`.

Observed tree: `MRoot` → `MFolderTrack` ("Eingang/Ausgang") → `MDeviceTrackEvent`; `MRoot` →
`MMidiTrackEvent` → `MMidiPartEvent` → `MMidiNote` …

### Notes — verified

`MMidiNote`: `IProjectObject2` +40, `IMidiEvent` +64, `IMidiNoteEvent` +152.

`IMidiEvent` (`280D584E-88EF-43EC-908F-7C22AE6994FB`):

| Slot | Function |
|---|---|
| 3 | status byte (0x90) |
| 4 / 5 | get/set channel (+0x20) |
| 6 / 7 | get/set **pitch** (u16 at +0x22; the setter writes directly, without undo) |
| 8 / 9 | get/set **velocity** (`(ctx, int, edit)`, undoable) |
| 10 / 11 | get/set +0xa8 (probably release velocity) |

### MIDI parts — verified

`MMidiPartEvent` has `IMidiPart2` at +104: slots 3/4 transpose, 5/6 velocity shift, 7
`initContent(unused, part)` creates the part's content container. Call `initContent` **before** setting the
times, because it resets the length.

## 5. Edit transactions: IProjectEdit

`PProjectEdit` from `createInstance`. One commit is one undo step.

| Slot | Function | Status |
|---|---|---|
| 3 | `setMode(int)`; 0 = undo (default), 2 = direct | static |
| 4 | `commit(project, const char* label)` | verified |
| 5 | `insert(ctx, event)`: tracks, parts, notes | verified |
| 6 | `remove(ctx, event)`: notes, parts; tracks need a context whose container is the track list | verified |
| 8 | insert track into a track list | static |
| 11 | `insertTime(project, at, length)`: moves everything after `at` back by `length` (not from/to: an insert at bar 3 of "to = bar 5" moved by 4 bars; found by the agent evaluation) | verified |
| 12 | `deleteTime(project, int flag, from, to)`: flag 1 cuts and closes the gap (`MDeleteTimeAction`), flag 0 clears the range and splits crossing parts (`MDeleteRangeAction`) | verified |
| 13 | `addStep(IEditStep*)` | static |

### Recipes (all verified)

`ctx(x)` = `IProject4.getEditContext(x)`, `edit` = new `PProjectEdit`.

| Operation | Steps |
|---|---|
| Add track | `IProject4.createTrack("midi")` → optional `setName(ctx(null), name, null)` → `edit.insert(ctx(null), track)` → `edit.commit(project, label)` |
| Rename track | `IProjectObject.setName(ctx(null), name, edit)` → commit |
| Delete track | `edit.remove(ctx(null), track)` → commit |
| New MIDI part | create `MMidiPartEvent` → `initContent(null, part)` → `setStart`/`setEnd` with `ctx(track)` and `edit = null` → `edit.insert(ctx(track), part)` → commit |
| Write notes | create `MMidiNote` → set pitch (slot 7), velocity (slot 9), start/end with `ctx(part)` → `edit.insert(ctx(part), note)` for each note → one commit |
| Delete notes | `edit.remove(ctx(part), note)` → commit |
| Change velocity | `IMidiEvent.setVelocity(ctx(part), v, edit)` → commit |
| Change pitch or timing | remove the note and insert a changed copy in the same edit |
| Insert / delete / clear time | `edit.insertTime(project, a, b - a)` or `edit.deleteTime(project, 1 or 0, a, b)` → commit |
| Move a part / audio event | `IProjectObject2.setStart(ctx(track), t, edit)` → commit; the length and the content move with it |
| Delete a part / audio event | `edit.remove(ctx(track), part)` → commit |
| Copy a MIDI part | edit 1: new part at the target → commit; edit 2: every note and controller rebuilt into `ctx(new part)` → commit (a part's content context exists only once the part is inserted) |
| Split a MIDI part | edit 1: new empty right part → commit; edit 2: events from the split point on move over (remove + insert), `setEnd` of the left part → commit |
| Copy an audio event | `MAudioEvent` primary vtable slot 26 `clone(0)` (copy constructor: same clip, offset, volume, fades, name) → `setStart(ctx(track), t, null)` on the copy → `edit.insert(ctx(track), copy)` → commit |
| Split an audio event | clone → `setStart`/`setEnd`/clip offset (old offset + distance to the split point)/fade-in 0 directly on the copy → insert; `setFadeOut(0)` and `setEnd(at)` on the original through the edit → commit (one undo step) |
| Volume / fades / mute | `IAudioEvent2` setters and `setMuted` with the edit → commit |
| Read / move the project cursor | no direct API: remember the locators, `Transport/Set Left Locator` (cursor → left locator) and read it, or set the left locator and `Transport/To Left Locator`; restore the locators |
| Time-stretch an audio event | `PAudioStretchCommand(factor, event, edit target)` like the pitch, plus clip offset / end / fades scaled by the same ratio in the same edit → commit |
| Transpose an audio event | `PAudioPitchCommand(factor, event, context edit target)` appended to the edit like `setVolume` does (see Audio events) → commit |
| Trim an audio event | new start: `setStart(ctx(track), t, edit)` (moves the event as a whole), then `setEnd` back to the wanted end and `setOffset(old offset + (new start - old start))`, all in one edit; new end only: `setEnd` → commit. Cubase keeps the offset ≥ 0, so a start before the clip's beginning is refused up front |
| Move a track into a folder | `edit.remove(ctx(old folder or null), track)` + `edit.insert(ctx(new folder or null), track)` of the same object in one edit → commit: the track keeps its parts and its channel (settings, inserts, routing); one undo step |
| Undo | command `Edit/Undo` |

**Part contexts follow the part lazily.** Event times through `ctx(part)` are project seconds: the `MEditContext`
(`start()` = `MContext` slot 31 → event position + an offset cached at `MEditContext+0x78`, converted with the
time format at `+0x50`) caches the part's position and is brought up to date only on Cubase's next idle pass.
Right after a part moved, its events still read (and would be written) at the old position. Every edit that can
move parts therefore takes a probe (one event per MIDI part, its time and its part's start) before the edit and
afterwards waits, off the main thread, until each probe reads its old time plus the distance its part moved
(`settle()` in project_api.cpp; usually one or two idle passes).

### Time formats of content nodes — verified

Every event list (`MDataNode`: a track's `MListNode`, a MIDI part's `MMidiPart`) has a time format at +0x38:
`{int type; …}` — type 0 = musical (two referenced objects: positions in PPQ through the tempo map), type 1 =
linear (`double` factor 1.0: seconds). `MEditContext` copies it (+0x50) and converts the seconds of the API.
A MIDI track's list is musical. `IMidiPart::initContent` takes the format from the part's parent; a part that is
not inserted yet has none and gets the linear default — its notes would stay at fixed seconds when the tempo
changes (and the part keep its length in seconds). New parts therefore get their track's format right after
`initContent`: `MEvent` slot 75 (content node, +0x58) of track and part, `MDataNode` slot 33 `timeFormat()` of the
track's list → slot 35 `setTimeFormat(fmt)` on the part's content (copies it and keeps the references). A whole part is copied with `MMidiPartEvent` slot 26
`clone(mode)`: 0 its own copy of the content, 1 empty, 2 sharing the content. The clone keeps the content's time format,
so a part goes onto a track with another time base by rebuilding it from its notes and controllers (`copyParts`).

### Tempo and time signature — verified

`IProject4` slot 13 → `ITempoTrack` and slot 14 → `ISignatureTrack` (both at +352 of `MTempoTrackEvent` /
`MSignatureTrackEvent`; not children of the root). Their `IProjectObject2` children are the events, created
through `IHostClasses` (CID = interface IID): `MTempoEvent` (`ITempoObject` at +64, `744BA1A4-81F4-4B37-B070-2929FB512527`)
and `MTimeSignatureEvent` (`ISignatureObject` at +64, `08EB2289-6242-4422-96DF-63D8F770BAF2`). Positions are PPQ (+0x58).

| Interface | Slot | Function |
|---|---|---|
| ITempoTrack | 3 / 5 / 6 | tempo at a position; `double secondsToPPQ(double)` (thunk −0x160 → `0x1008e6254`); PPQ → seconds (`0x1008e672c`) |
| ITempoTrack | 7 / 8 | `setFixedTempo(float)` (direct, no undo) / `fixedTempo()` |
| ITempoTrack | 9 / 10 | set / get "tempo track off" (the project plays the fixed tempo) |
| ITempoObject | 3 / 4 | `bpm()` → float / `setBpm(ctx, edit, float)` (`MSetTempoCommand`) |
| ITempoObject | 5 / 6 | type (0 jump, 1 ramp from the previous event) / `setType(ctx, int, edit)` |
| ISignatureObject | 3 / 4 / 5 | numerator / denominator (int16) / `set(ctx, num, den, edit)` |

Recipe: all positions of new events are set (directly, before insert) while the old tempo map still applies;
removals, `setBpm` and inserts go into one edit, so bars keep their place. `GetMusicalTrack` reports no ramps,
so the time map asks each tempo event for its type (`ITempoObject` slot 5). A ramp is set with `setType(ctx, 1,
nullptr)` on a new event before its insert (`0x1008e5684` only writes +0x60 when no edit is given), or through the
edit on an existing one.

Ramp shape, verified: Cubase's seconds → PPQ (`0x1008e6254`) takes the events around the position; if the later
one has type 1 it uses the slope k = (bpm₁ − bpm₀)·480 / ΔPPQ (bpm from the class vtable +0x498, PPQ at +0x58,
seconds at +0x50) and returns PPQ = (exp(ln bpm₀ + k·Δt/60) − c)·480/k with c = bpm₀ − k·PPQ₀/480: the closed
form of a tempo linear over the beats, the model `TimeMap` uses. The live suite sets a ramp 120 → 60 bpm over
bars 1–5 and compares Cubase's own part positions in seconds with the model (bar 3 at 4.603 s, bar 5 at
11.090 s; a jump would give 4 s and 8 s).

### Audio events (MAudioEvent) — verified

`MAudioEvent` (0x140 bytes): MEvent at 0, `IProjectObject2` at +40, `IAudioEvent2` at +64 (IIDs
`21FFE452-D832-40D6-AE8B-6DB6AE400165` and `31AFE552-A834-51D6-FE9B-6AB6FE41017A` give the same sub-object). Fields: clip
+0x48, volume (linear float, 1.0 = 0 dB) +0x58, fade-in / fade-out objects +0x90 / +0x98, name +0xa8.

| IAudioEvent2 slot | Function |
|---|---|
| 3 / 4 | `getClip()` → IAudioClip2 / `setClip(ctx, clip, edit)` |
| 5 / 6 | name |
| 7 / 8 | `getVolume()` → float (linear) / `setVolume(ctx, float, edit)` |
| 9 / 10 | `getFadeIn(ctx)` → seconds / `setFadeIn(ctx, double, edit)` |
| 11 / 12 | `getFadeOut(ctx)` / `setFadeOut(ctx, double, edit)` |
| 13 / 14 | fade curve objects |

**Pitch (Transpose / Fine-Tune of the info line) — verified.** One double, the pitch factor, in the event's attribute
list under the key `PitF` (1.0 = original): factor = 2^((100 · semitones + cents) / 1200). The info line shows the
nearest semitone and the rest in cents (within ±50). Cubase plays it with real-time pitch shifting, the length stays.
Read: 0x10011e11c(MAudioEvent*) → double. `IAudioEvent2` has no setter; the info line (MAudioEventController,
field 0x22879) builds `PAudioPitchCommand` (0x38 bytes, ctor 0x1001469d0(this, event, edit target, d0 factor);
+0x20 edit target, +0x28 event, +0x30 factor). MCP for Cubase sets it with the recipe of `IAudioEvent2::setVolume`
(0x1001202bc), which does the same for the volume: edit target = the MContext's virtual at vtable byte offset 0xd8,
`new` + command constructor, then 0x1008801c0(edit's CmObject, command) appends it to the IProjectEdit. The change
is part of the edit's undo step like volume and fades. All of it is found by code: the setVolume body and the
constructor (its vtable reference) as patterns, the append function through setVolume's call, the 0xd8 from
setVolume's `ldr`, the size from every `mov w0, #0x38; bl new; ...; bl PAudioPitchCommand`.

**Time stretch (realtime) — verified.** The same pattern with the attribute `StrF` (stretch factor relative to the
original audio, 1.0 = none; read 0x100120f58) and `PAudioStretchCommand` (0x38 bytes, ctor 0x100146b90 with the
same arguments and layout as the pitch command; its do-slot swaps the factor in and out for undo). Cubase's own user
is "Sizing applies time stretch" (0x1000f1454): it clamps the factor to 0.1..10 (the algorithm's limits) and adds,
in the same macro, the stretch command and a sizing command that scales the event's length and clip offset by the
same ratio, and scales the fades. MCP for Cubase does the same in one edit: stretch command, offset, end, fades. A 1 kHz
/ 500 Hz test file stretched ×2 plays 1000.0 Hz and 500.0 Hz in twice the time; ×0.5 halves it; undo restores it.

**Edit setters work on the event as it was.** In one IProjectEdit, `setStart` moves an event as a whole, and a later
`setEnd` in the same edit is applied relative to the event's start before that move (measured: start bar 2 + end
bar 4 ended at bar 5). Trimming the start therefore passes `old start + (new end − new start)` as the end.

**Renders follow some edits one idle pass late.** Cubase derives an audio event's fade data (and applies the undo
of an event volume) on its next idle pass; an `ExportMix` started right after the edit plays the old state
(measured: always for fades, under 50 ms until it is current). Every render therefore waits 150 ms first.

Cubase commands (`Edit/Duplicate`, `Edit/Split at Cursor`, `Edit/Select None` ...) act on the window that has the
focus and are refused while Cubase is not the active application, so the arrangement edits do not use them.

## 6a. MIDI controllers, markers, mixer, inserts

### Controller events — verified
All MIDI event classes carry IMidiEvent at +64 (3 status, 4/5 channel, 6/7 data1, 8/9 data2) and ICurvePoint at +152.

| class | CID | status | data |
|---|---|---|---|
| MMidiController | FDFDD52839AC47218AE561E2FCF7FF81 | 0xB0 | d1 controller, d2 value |
| MMidiPitchBend | DECCA72942C74C79BEEC58CCD36AFDAF | 0xE0 | d1 LSB, d2 MSB |
| MMidiAfterTouch | 5B18C5B66C2E45EABF6A173E5D3FC6C3 | 0xD0 | d2 value |
| MMidiPolyPressure | 2A5B2CA7495844B195197905D815767B | 0xA0 | d1 pitch, d2 value |
| MMidiProgramChange | 353F16A741F64D4FB3FF74EDC2AFD3FD | 0xC0 | d1 program |

### Markers — verified
MMarkerEvent `0499AB46…2D35` (position) and MRangeMarkerEvent `B52FC642…F81B` (cycle). Create, then setStart/setEnd/
setName with the marker track's edit context, then `IProjectEdit::insert(ctx, marker)` and commit. Markers are only
visible when a marker track is in the track list: `IProject4::createTrack("marker")`, insert into the root context,
commit. `IProject4` slot 12 returns the marker track used for new markers (a hidden default one before that).
The arranger track is `createTrack("arranger")` → MPlayRangeTrackEvent. Its events (MPlayRangeEvent) are not a
host class, but the class's own factory (code pattern `MPlayRangeEvent::create`) builds one. It is set and inserted
like a marker, because `IProjectEdit::insert` takes any MEvent. This is verified (`write_arranger`; details in
docs/research/native-chords-articulations-arranger.md).

Arranger chains are read in memory and written through the arranger editor's own functions (code patterns
`PlayOrder::*`). Each of those registers one undo step of its own, so `write_arranger_chain` reports several. The
active chain is switched with `MPlayOrderChangeActiveListCommand`, registered with `CommandManager::registerExecuted`
(which also runs it). Creating or deleting a chain sets the active chain directly, outside the undo history, so the tool
puts a switch command in front that brings the right chain back on undo. Arranger mode is the `playorderactivate` value
of the arranger track's controller. Cubase attaches that controller on a later user interface pass, so the tools wait
briefly for it after the track was created.

### Chord track events — verified
`createTrack("chord")` → MChordTrackEvent. MChordEvent is host class #54. `IChordEvent`:
- slot 9 setStructure: bit k = interval k+1 above the key;
- slot 10 setKeyNote;
- slot 11 setBassNote;
- slots 3, 4, 5 read them back.

Set the key, then the bass, then the structure, and insert like a marker (`write_chords`).

### Mixer channel — verified
`ITrack` (RTTI base `Steinberg::ITrack` of the track event) slot 7 returns the channel (VSTAudioChannel etc.).
Its `IController` subobject slot 4 `lookup(const char* name)` returns `Binding::Value` objects owned by the channel.
Names come from a table of global `const char*` (around static 0x104220150): `volume`, `mute`, `solo`, `listen`,
`monitor`, `recordEnable`, `inputGain`, `inputPhase`, `name`, `latency`, `meter`, `panner/<VST param>` (e.g.
`panner/PanPosCenterX`, `panner/PanLaw`, `panner/PanStereoMode`, `panner/bypass`), `eqs:bypass`,
`eqs:band<n>:{on,type,freq,gain,q,inv}`, `inserts:bypass`, `sends:bypass`, `strips:bypass`.

* Binding::Value: 29 setValue(int), 30 getValue, 31 min, 33 max, 36 getNormalized() float, 37 setNormalized(float).
* VSTVolumeValue: 116 getGain() float (linear), 118 setGain(float), 120 dbToPosition, 121 positionToDb.
  Fader position 0..32767, 25856 = 0 dB.
* Pan (VstParamValue `panner/PanPosCenterX`): normalized 0..1, 0.5 = centre.
* Mixer changes are not undo steps.
* Channel output: `outputBus` (`VSTBusValue`, a `UMenuValue` like a send's destination): the entries of its menu
  (`Stereo Out`, `Left`, `Right`, `Gruppe - <name>` …; only routings without feedback are offered) are chosen
  with `IValue2::setInt(tag)`, 0 = not connected. `outputGroupBus`, `outputFxBus`, `outputMixBus` and
  `outputSideChainBus` are filtered views of the same menu (`VSTBusFilteredValue`); side-chain inputs appear only
  once a plug-in's side-chain input is activated (see below).
* Side-chain: `inserts:slot<n>:activateSidechain` and `strips:slot<n>:activateSidechain` (Binding::Value, the
  plug-in window's side-chain button; set through the edit protocol). Once on, every other channel's send and
  output menus offer the input as `Side-Chain-Eingänge/<track>: Ins. <n> - <plug-in> [Mono]` (strip modules:
  `<track>: Strip <n> - <module>`); a channel's own menus never list its own inputs. Cubase accepts the switch
  for plug-ins without a side-chain bus too (DJ-Eq) but then offers no input, so MCP for Cubase checks the menu of
  another channel and switches back. Switching off leaves sends pointing at the input; MCP for Cubase clears them.
* `solo` reads 1 also on output (and input) buses while anything routed to them is soloed (implicit solo). Switching
  a bus's solo explicitly makes everything feeding it audible, so renders of single tracks (`tracks` in
  `export_mix`/`analyze_audio`, `compare_tracks`) solo only track channels, never buses, and put every solo button
  back afterwards. A soloed track is heard with its inserts, the groups it is routed to and its sends' FX returns.

### Binding::Value edit protocol — verified (the key to audible changes)
The setters above (29, 37, 118) only change the model: the button lights up, the audio does not change.
A UI control drives a value with **51 beginEdit, set, 50 performEdit, 52 endEdit(false)**. performEdit notifies the
global edit observer and the owner (`*(value+0x28)` slot 18, paramChanged), which hands the value to the audio
engine, the plug-in or the automation state. MCP for Cubase wraps this as `editValue()` and uses it for volume, pan,
mute, solo, insert bypass, plug-in parameters and sends. Verified by rendering: mute → silence, −6 dB → −26 LUFS
(from −20), pan −100 → empty right channel, DJ-Eq gain cuts audible.

IValue2 (subobject at +16): slot 3 getString, 5 getValue, 6 setInt (= 29 + 50), 18 fromString (model only, no
performEdit). Plug-in text values are therefore parsed with fromString, the normalized result is read back, the old
value restored and the result applied with the edit protocol.

### Channel strip and channel EQ — verified (values; audible checks in the live suite)
Same `IController::lookup` as above. EQ: `eqs:band<1-4>:{on,type,freq,gain,q,inv}` are `VstParamValue`s,
`eqs:bypass` a `Binding::ValueProxy`. `IValue2::fromString` parses "1000", "1.5 kHz", "-6 dB", "2" (Q) but not filter
type names; the type is a stepped value (`Binding::Value` slot 33 `maximum()` = 7) whose step names differ per band
(band 1: Parametric I/II, Low Shelf I–IV, High Pass I/II; band 4 the high-side counterparts). The names are read by
setting each step in the model and restoring the old value; the chosen step is then applied with the edit protocol.

**The EQ of a loaded project sleeps.** In a project loaded from disk, a channel's EQ (`VstCtrlEQ`) takes edited
values into its model and the MixConsole shows them, but the audio does not change until audio runs through the EQ
while something is registered with its spectrum display. The EQ view registers when it opens (`eqs:fftUseCount` +1;
VstCtrlEQ `paramChanged` → "enableSpectrum"); after one processed block the EQ follows every change, also after the
view closes. Channels created in the session were awake already (their EQ is shown in the inspector). With the
transport stopped Cubase processes nothing on a silent channel, so registering and unregistering at once does not
wake it. MCP for Cubase registers (edit protocol on `eqs:fftUseCount`) when set_channel_eq changes a channel and
unregisters after the next render (`export_mix`/`analyze_audio`), which has run audio through the EQ. Found in a real
project: edits became audible only after the channel settings had been open once; `eqs:active`, `eqs:changed` and the
band switches alone did not wake the EQ.

Strip modules: `strips:slot<n>:effectType` (`VstEffectTypeValue`, menu as for inserts), `strips:slot<n>:bypass`,
`strips:slot<n>:param:<i>` (`VstParamValue`, named through the plug-in's IEditController), `strips:bypass` for all.
In the default order slot 1 offers Noise Gate, 2 Standard/Tube/VintageCompressor, 3 is the EQ position (empty menu),
4 DeEsser/EnvelopeShaper, 5 Magneto II/Tape/Tube Saturation, 6 Brickwall Limiter/Maximizer/Standard Limiter. The
slots can be reordered by the user, so MCP for Cubase finds a module kind by the modules a slot offers, not by number.
Loading/unloading is `IValue2::setInt(tag)` as for inserts. None of this is an undo step.

Instrument parameters (issue #64): an instrument track's channel (`VstInstrumentChannel`) resolves only
`effectType` (the instrument) and channel values such as `freeze`; it has no `param:<i>`. The parameters live on the
plug-in's own controller, `VstCtrlInternalEffect`, whose `IController::lookup("param:<i>")` returns the same
`VstParamValue`s an insert exposes (for an insert, `inserts:slot<n>:param:<i>` on the channel resolves to exactly
these objects). It is reached from the instrument's `VstEffectTypeValue`: the value points to its `ASynthSlot`
(inserts: `APluginSlot`), and the slot holds the `VstCtrlInternalEffect`. MCP for Cubase follows that chain by RTTI class
name (the first field of that class), not by offset (found at +40 and +600 in 16.0.5). Found live with the debug-only
`_lookup`/`_scan`/`_on` arguments of `get_plugin_params`, and by the `VstCtrlInternalEffect` lookup function, which
compares the name with "param" and "title" and resolves units by index.

### Automation playback — verified
`IAutomation` slot 9/10 (setRead/isRead) is a node flag only (bit 0x800 at node+0x50); it neither lights the R button
nor connects playback. The R button is the channel value `readEnable` (IController lookup); setting it with the edit
protocol makes written curves audible. write_automation adds an anchor point at 0 with the current channel value when
it writes the first points of an empty lane after the start (otherwise Cubase plays the first value from 0).

### Removing an automation lane — verified
A lane is a `MAutomationTrackEvent` (an `MTrackEvent`; `IAutomationTrack` at +352) in its track's `MAutomationNode`,
which is itself an `MTrackList` (IAutomation at +272). Creating one (`IAutomation::trackFor(kind, 1)`) is no undo step,
and a new audio track already has its empty volume lane. `PProjectEdit::remove` (`0x100880628`) builds, for a track
event, `MTrackList::removeCommand(event, list)` (`0x100912a88`, returns a new `MMacroCommand`) with the edit context's
track list and hands it to `ProjectEdit::addCommand`; but the context of a lane (`IProject4::editContext`) only gives
the project's own track list (`MEditContext +0x28`). MCP for Cubase calls the same two functions with the lane's
`MAutomationNode` as the list, in its own edit: one undo step "MCP: Automationsspur entfernen". Undo brings the lane
back with its points, redo removes it again (checked live). `write_automation remove_lane` uses it, and a revert of a
call that created a lane runs it after all undo batches, only while the lane is empty.

### Send and plug-in lanes — verified
The lanes of a track are a list in its `MAutomationNode`: head at node+0xb0, each `MAutomationTrackEvent` links on at
+0x10 and points to its device entry (`MAutomationTrack`) at +0x50; the entry's owner is at entry+0xd8 and the lane's
tag at lane+0x170. A send level lane is tag 0x1001 with the send's `ASendSlot` as owner (reached from the send's
`VSTVolumeValue`), a plug-in parameter lane is 0x1069 + the VST3 param id with the slot's `VstCtrlInternalEffect` as
owner (the instrument parameters' route: effectType → `APluginSlot`/`SynthSlot` → `VstCtrlInternalEffect`). Every
object on the walk is checked by RTTI; the points come from `IAutomationTrack` at lane+0x160 as for volume and are
written the same way (`MParamEvent` through the lane's edit context, one undo step).

A missing lane is created with `IAutomationEx::laneFor` (the node's interface at +0x118, slot 3, located by its
fingerprint): `(const char* path, ParamID tag, int create)`. The path is the device's below the channel device, its
names joined with a backslash ("Sends\Slot 2", "Inserts\Slot\<class id>-0"); MCP for Cubase reads it from the devices
themselves (name: `Steinberg::String` at +0x18, parent at +0x30) up to the first entry's owner, never builds it from
assumptions, and accepts the new lane only when the walk finds it by owner and tag. Creating a lane is no undo step.
`IAutomation` slots 12/13 (the FUID search) are not called. Details: docs/research/automation-lanes-sends-plugins.md.

### Undo history and hand edits — verified
The project's undo manager is `*(*(project + 0x178) + 0xd0)` (`0x1008c7fd4`), the `IUndoManager<GAction>` subobject
(+16) of `GUndoManager`; its slot 4 (`0x102beeffc`) takes a new action and forwards to the primary vtable slot 27
(`0x102beb29c`). MCP for Cubase does not read the stack itself: whether the user edited since a change set comes from the
watcher, which counts every change notification of the project root (`IUpdateHandler`, see events.md) that arrives
while no tool changes the project. Cubase sends one for every step in the undo history, including an undo or redo
from the Edit menu, so an edit that leaves the content as it was (moved and moved back) still counts. Notifications
within a second after a tool's change are that tool's (the window stays open the whole second, also across calls
that change nothing: Cubase posts some of them after the watcher's next pass). `revert_changes` undoes only if the count is the same as
after the set's last change and the content fingerprint matches; otherwise it deletes what the set wrote. Checked
live: a change set, then Undo and Redo from Cubase's Edit menu: the plan switches from "undo (2 steps)" to "delete
the notes it wrote". A change without undo steps that an older change's undo takes back is not restored on its own
(`RevertPlan::coveredByOlder`): a `follow_chord_track` that switched a track off after an older call of the set
started it following (setting the mode back would make Cubase recompute the notes, so the fingerprint would no
longer match and that undo would be refused), and a restore on a track the set added (a loaded sound). The plan
lists such a change as "nothing of its own" and marks it done with that undo.

Counting a change's steps from the history itself: `GUndoManager` +0x78 is the current `GActionNode` (it moves back
on undo and forward on redo), `GActionNode` +0x10 the previous one. `follow_chord_track` notes the current node
before the change and walks back from the new one to it (at most 64 nodes); Cubase transposes a following track in
steps of its own that no tool call returns. The pointer is only compared, never followed after the walk.

Exact restores: the recovery reads mixer, send, EQ and plug-in values unrounded (internal `_exact`, not in the
schemas; EQ bands carry `_normalized` freq/gain/q, applied after the shown numbers), so a restore sets the very value.

### Copying a whole track — verified

`MTrackEvent::clone (0)` (slot 26; 0x100128674 audio, 0x1008f2218 the others) writes the track into a memory archive and
reads a new one from it: parts, automation, mixer channel, plug-ins with their state, sends, instrument. "Duplicate
Tracks" (0x101c7c6dc) uses it, but works on the selection of the project window. `duplicate_track` takes the copy of one
track, names it before it is inserted and adds `MTrackList::insertCommand (track, list, index, 0, 0)` (0x100912514, what
`IProjectEdit::insert` builds with index -1 for the end) to an edit: one undo step. The list is the parent's track node.
The copy of an instrument track has its own instrument instance and sounds alike (render check).

### Recording setup — verified

- **Arm and monitor:** the names `recordEnable` and `monitor` of a track channel's `IController::lookup`, for audio and
  instrument channels and for the `PMidiChannel` a MIDI track's `ITrack::channel` returns; set with the edit protocol.
- **Input:** audio channels have `inputBus` (a `VSTBusValue`, as `outputBus`). MIDI channels have `input`, a
  `Binding::ValueProxy` whose target (slot 109) is a `PPortValue`, a `UMenuValue` with the port ids as tags (0 = not
  connected). An instrument channel passes names it does not know to its own MIDI channel, so `input` works there too.
- **Metronome and count-in switches:** `metronomeOn` and `precountOn` of the transport device (host class 04521A9D-…).
- **Metronome Setup:** `TMetronomeController` (made by 0x101da8bb4, where Cubase registers the `IController` "Metronome";
  the caller owns it). It reads the settings when it is made; a changed value is stored and the metronome reloaded by its
  own `update` (0x101db21b4). Names: `precountBars` (1 to 16), `inRecord`, `inPlay`, `midiClick`, `audioClick`.

Checked live: a take lands only on the armed track, and one bar of count-in delays it by that bar. Cubase shows a bus
from a submenu as "Left - Stereo In", but a MIDI port without its device; `input_choices` lists them that way.

### Group channels — verified
`IProject::createTrack("group")` + IProjectEdit insert gives a group track whose channel the audio engine never
processes (sends and outputs into it are silent; its track memory lacks the channel configuration the Add Track
dialog sets: +0x188 channel count 1 instead of 3, no meter scale). Cubase itself creates groups only through
AddTrack with a configuration. The dialog-free path is `FolderGroup::Services::createTrack` (static 0x100a5fa40,
`(bool group, MFolderTrack&, AddTrack::Configuration* = default from folder, MMacroCommand&)`):

1. `operator new(0x48)` + MMacroCommand ctor 0x1008686b0
2. 0x100a5fa40(1, folder, nullptr, macro) → new MDeviceTrackEvent (group)
3. register the macro as one undo step: 0x100866d70(macro, resourceString(0x104b46f60), projectOf(folder) 0x1008a7f14)
   — the same sequence as the folder context menu (0x100a61de4)

These functions are not virtual: MCP for Cubase finds them by their code (docs/robustness.md, §3) in whatever build
runs, and refuses when a pattern is not found exactly once. The folder is an existing folder that already holds group channels, otherwise a new folder "Gruppen". The name is set
directly (no undo step of its own) before the macro is registered, so a group is one undo step (two with a new folder).
Cubase names a folder group after its folder by default.
Group/FX channel tracks (MDeviceTrackEvent) appear in the track list with type `group` / `fx` (from the channel
class).

### FX channels — verified
`FolderGroup::Services::createTrack` only makes group channels (7) or instrument-stack MIDI tracks (0x15). FX
channels come from the Add Track command, which normally opens the dialog. MixConsole skips it when a plug-in is
dropped on empty space (0x1003a1cf8): it builds a `GAction` (FObject + IObjectMessage, 0xc0 bytes, ctor
0x102c89fa4(this, "AddTrack", "FX Channel")), sets the int attribute `CreatedByDropOperation` = 1 (0x102c8a3e0:
`add x0, x0, #0x90; mov w3, #0; b set`) and interprets it (0x102c8a82c(action, 1): message "Interpret" with
"Action" to the command interpreter, synchronous). The project window's AddTrack handler (0x10178fbdc) then creates
the channel with the default configuration and no effect (no `FxRuntimeID` / `SourceInsertSlot` / `VstPreset`),
puts it into Cubase's FX folder ("Effekt", created on demand) and registers one undo step itself.
`NoAutoSelect` = 1 keeps the selection. MCP for Cubase finds the drop handler by its code and the three callees through
its calls (`FUNCTION_VIAS` in the generator: each callee's own code is checked, not searched), and the size from the
`mov w0, #0xc0` before `operator new`. The new channel is the `fx` track that was not there before; Cubase names it
"FX 01-" (the plug-in name would follow the dash). A name is set in a second undo step.

### Insert slots — partly verified
The channel's `ASlotFolder` objects sit at +0x1510.. of the IController subobject (inserts at +0x1518). Their slot 73
is a lookup too: `slot<n>:effectType` → `VstEffectTypeValue` (UMenuValue/IntValue; IValue2 at +16, IOptionMenu at +72).
**Its value is not a menu index**: value = 1 + id of the plug-in class, 0 = no effect (toString, slot 69, calls
`classes("Audio Module Class", value - 1)`). The class registry is the global at static 0x104b62108: a map at +0x80
from category name to `vector<ClassInfo*>`; ClassInfo has the category at +0x60 (std::string), the id at +0xf4 and its
name via vtable slot 26 (0xd0). The list contains instruments too: setting an insert slot to the id of an instrument
(Buchla Easel V) crashed Cubase in the plug-in's initializer. Only ids of classes that appear in the slot's own
effect menu (IOptionMenu slot 5 → UMenu, filled by VstEffectTypeValue slot 106, flat items via UMenu slot 59,
title via item slot 4) may be set.

### Plug-in identity (class ID) — verified (issue #61)
A plug-in instance (`Steinberg::VstCtrlEffect`, reached from any of its parameters through `VstParamValue::plugin`)
embeds its VST3 class ID as a `Steinberg::FUID` member: vtable pointer, then the 16 bytes of the TUID, at +0x460 on
16.0.5.174. A second `FUID` member later in the object (+0x998) stays empty. MCP for Cubase finds the member by its RTTI
(the first non-empty embedded `Steinberg::FUID` in the first 0x800 bytes), not by the offset. The 32 hex digits are
the same as the `cid` in Cubase's VST3 cache (`Cubase Pro VST3 Cache (arm64)/vst3plugins.xml`): checked for Raum and
Dirt (Native Instruments) and StereoDelay (Steinberg, not in the cache: `001DCD3345D14A13B59DAECF75A37536`).

### Audio quantize (slicing at attacks) — verified

`quantize_audio` needs nothing new from Cubase: it renders the track on its own (`ExportMix` with the
track soloed, as `analyze_audio` does), finds the attacks in the render (`Audio::onsets`: 2 ms blocks of the
pre-emphasized mono signal, the jump against the loudest block of the 30 ms before, peak-picked, at least
50 ms apart, then the first sample reaching a fifth of the next 10 ms' peak), and plans slices that start
5 ms before each attack. Each slice is a copy of its audio event (`cloneAudioEvent`, as for splitting) with
start, end and clip offset set before it is inserted; the event itself is removed in the same `ProjectEdit`,
so the whole operation is one undo step. Rules of the plan: two attacks that land on the same grid point
stay one slice; a slice that the next one moves onto ends there, and one left shorter than 5 ms (the silence
before an attack that moved earlier) goes away. Gaps cannot be closed by letting a slice play on (that brings
in the next attack: measured as a doubled, early hit). `gaps: "stretch"` (default) therefore time-stretches
each slice but the last of an event with the same recipe as `update_events` (stretch command, then clip offset
and end scaled by the ratio r, after the insert, in the same edit), so that it ends where the next slice
starts; ratio 0.5..2. The attack sits `att` (5 ms) into the slice and moves to `att·r`, so the slice starts at
`target − att·r`, r = (next start − target) / (length − att); the slices are planned from the last one of an
event backwards. `gaps: "silent"` leaves the gaps. Moving the original event with `setStart` and trimming it with `setEnd` in the same edit as the
inserts did not work: Cubase dropped the whole edit when one of the planned slices had a negative length.

Verified with 16 synthetic hits on eighths, each 5–80 ms off: all 16 found to the millisecond, all within
0.1 ms of the grid afterwards, strength 0.5 halves every distance, undo restores the event. With legato notes
(each sounding until the next): silent gaps up to 44 ms; with stretching (15 slices, 0.84–1.23×) the longest
silence is 2 ms (the joint fades) and every attack within 0.8 ms of the grid.

**Stretched attacks, measured and corrected.** The stretch itself moves an attack: in Cubase Pro 16.0.5 by up to
0.4 ms, roughly against the ratio (a slice stretched ×1.23 sounds 0.4 ms early, one at ×0.84 0.2 ms late); in
Cubase Elements by up to 1.6 ms and not in proportion to the ratio (its algorithm differs). A correction that also
changes the ratio does not converge in Elements (1.6 → 0.9 ms after three passes): a ratio a fraction of a percent
different places the attack differently again. So the tool layer renders the result (from 100 ms before the
range, or a first attack that moved before the event's old start is missed), finds each stretched slice's attack
within 6 ms of its target, undoes the step and plans again with `_corrections`: each stretched slice keeps the ratio
from its planned positions and only moves by the measured shift, ending at the next slice's start. Measured in
Elements: 1.6 ms → 0.0 ms after one pass; the extension's undo counter drops
the step it took back, so the call stays one undo step. A project changed meanwhile is never undone.

### Presets (MediaBay) — verified
**Index.** The MediaBay index is an SQLite file. Current versions keep it in the Steinberg MediaBay Server
(`~/Library/Preferences/Steinberg MediaBay Server/mediabay3.db`). `~/Library/Preferences/Cubase <major>/mediabay3.db` can
be months old: on the test machine it did not know the Cubase 16 content container. list_presets uses whichever of the
two was written last. Table `media`, `MediaType = 'VstPreset'`, with FileName, PlugInName, PlugInCategory,
MusicalCategory/SubStyle/Character/Style and `url`. Factory presets are `vstsound://<container GUID>/<path>`. The index
also lists containers that are no longer installed (e.g. HALion Sonic SE content after HALion Sonic replaced it).
Cubase cannot open those, so list_presets checks one preset per container (a medium of kind 3 = unreadable) and leaves
unreadable containers out. User presets come from scanning `~/Library/Audio/Presets` and `/Library/Audio/Presets`
(the plug-in name and category from the file's Info chunk).

**Medium.** A drop creates the medium:
1. `FNPath(this, const char16_t* path, flag)` (0xe0 bytes). **The text is UTF-16.** Passed UTF-8, the path is garbage
   and every preset reads as kind 3. vstsound:// URLs work as paths: the folder part is
   `vstsound://GUID/VST3 Presets/.../`.
2. `VstPresetMedium(this, FNPath*)` (0x48 bytes), which reads the preset's attributes.
3. `VstPresetMedium::kind`: 0 instrument, 1 effect, 2 modulator, 3 unreadable.

**Instrument preset.** As the inspector drop does (VstPresetDropTarget, 0x101750cbc):
- ObjectList init(list, 0, -1) and append(track),
- `MediaApplier::instance()->apply(medium, list, 0)`.

The track's instrument is replaced by the preset's plug-in with that program.

**Effect preset.** As the drop of an effect preset (0x1017401c8, args {track, slot -1, medium}) does:
- `VSTChannel::ofTrack(track)` (0x1017ece48),
- the channel's insert slots at +0x1558,
- `InsertSlots::firstFree(inserts)` (index or -1),
- `InsertSlots::loadPreset(inserts, index, medium)` (0x1003b5230). It puts the preset's plug-in with that state into the
  slot, replacing what is there.

The index is 0-based, so insert slot = index + 1. Verified on REV-X Plate "Female Vocal":
- the parameters differ from a freshly inserted REV-X Plate in exactly the preset's values (Reverb Time 2.33 s vs
  2.66 s, Initial Delay, Decay, HPF, LPF),
- an explicit slot 4 lands in slot 4.

Like set_insert, this is not an undo step.

**Presets of plug-ins Cubase does not offer.** MediaBay still lists presets of plug-ins that are not installed (say,
HALion 4 presets when only HALion Sonic is). Loading one makes Cubase show a modal "The preset could not be loaded"
dialog that blocks the main thread until someone clicks OK. `load_preset` and `audition_sounds` therefore check the
preset's plug-in (from MediaBay) against the plug-ins `list_plugins` offers before loading, and refuse it (allowing a
version suffix such as "Groove Agent SE" / "Groove Agent SE 5").

## 6b. Change notifications — verified

What `watch.cpp` uses for events ([events.md](events.md)). `IHostClasses::createInstance(IUpdateHandler IID)`
returns Cubase's `Steinberg::UpdateHandler`, the dependency mechanism of the VST3 SDK's Base library
(`pluginterfaces/base/iupdatehandler.h`): slot 3 `addDependent(FUnknown* object, IDependent*)`, slot 4
`removeDependent`. The `object` must be the identity (`queryInterface(FUnknown::iid)`) of the active project's
`IProject4`, which is the `MRoot`.

| Dependent on | What arrives |
|---|---|
| the active project (`MRoot` identity) | `IDependent::update(obj, kChanged)` twice per undoable edit, on the main thread: edits in Cubase's window, edits through `IProjectEdit`, undo and redo. Nothing while idle. |
| the same, non-undoable changes (mute button, mixer, selection, transport) | nothing |
| a project that is closed | no `kWillDestroy` / `kDestroyed`; Cubase stays stable, the dependency stays (it is never removed for a closed project) |
| track objects, the folder track | nothing for rename or notes (only the root reports) |
| `Transport::TransportDevice` (singleton via host classes), `SelectionProvider` | nothing for play, stop, cycle, locate or selection; `IController::lookup` on the transport device found none of 239 candidate value names |

`Transport::TransportDevice` (host class `04521A9D-85484860-9242C980-902A7281`, a singleton; `createInstance`
returns its `ITransportDevice3` subobject at +696): slot 5 `isRunning()` returns a byte field (true while playing or
recording; verified by comparing the object's memory stopped and playing, and live with play and stop by hand and
through the `transport` tool). `ITransportRegistry` (subobject +720) has two methods that set and clear a single
pointer: not a listener list, so MCP for Cubase does not register there.

The notification says only that something changed; what changed comes from comparing a digest of the project
(tracks, parts, note count and hash, markers, tempo) with the one taken after the last tool call. Not explored yet:
`IProjectNotification`, `IProjectStorageNotification` and `IApplicationEventHook` / `IEventHookRegistry`
(`PlugEventHandler`), probably how Cubase announces open, close and save itself; decompile the registry before any
call.

## 6. Commands — verified

`GCommandManager` (singleton, `*0x104b585d0 + 0x18`) returns `IActionManager2`:

- slot 7 `dispatch(const char* category, const char* name)` → 0 executed, 1 not executed (unknown or disabled), 4 failed
- slot 8 `isDisabled(category, name)` → 0 = available

Names are the English internal names from `~/Library/Preferences/Cubase 16/Key Commands.xml` (about 2250
commands in 68 categories), e.g. `Edit/Undo`, `Edit/Split at Cursor`, `MIDI/Quantize`, `Transport/Start`.
Commands that open a dialog (for example `AddTrack/MIDI`) block until the user closes it.

## 7. Other interfaces found (not used)

| Where | Interfaces | Possible use |
|---|---|---|
| `OmnivocalAgent.bundle` (Yamaha) | `IProjectEditHook`, `IEditStep`, `ISKIEditExecution` | Writes notes and lyrics into parts; another route into edits |
| `araservice` | `IARAContentAccess`, `IARAAudioReader`, `IARAPlaybackRegion` | Read audio and note content |
| `hostchannelaccess` | `IMixerGainPropertyNotification`, `IProjectNotification` | Observe the mixer |
| `linkservice` | `ITransportStartResolver`, `ITimerCallback` | Ableton Link, transport |
| `Filters/dawproject.bundle` | DAWproject import/export | Project snapshots |
| almost all components | `IActionHandler` (`7A43C28E-BAC2-48D1-B72D-1AA220FEBF10`, probable) | How actions reach components |

Cubase has the entitlements `get-task-allow` and `disable-library-validation`: debuggers can attach and unsigned
bundles load.

## 8. Debug tools

The debug tools (`debug_inspect`, `raw_request`, `debug_runloop`, `debug_windows`, `debug_event`) are hidden unless
debug mode is on (`CUBASE_MCP_DEBUG=1` for the Cubase process, or this file: a regular file, not a folder or a
link), and then only for clients in the mode `full`:

```bash
mkdir -p ~/Library/Application\ Support/cubase-mcp && touch ~/Library/Application\ Support/cubase-mcp/debug
```

Then restart Cubase. `debug_inspect` actions: `describe` (class, bases, RTTI), `qi`, `vtable`, `call` (vtable
slot or static `function` address; arguments: numbers, `'#N'` handles, `'str:..'`, `'str16:..'`, `'buf:N'`,
`'f:1.0'`), `adopt` (raw pointer → handle), `read` (memory), and `watch` / `unwatch` / `events` (register a
probe dependent on a handle through the update handler and list the notifications it received). `debug_event`
puts an event into the journal, for testing clients. Roots: `context`, `host`, `plugin`, `handler`.
Calls are guarded against `SIGSEGV`/`SIGBUS`, but a wrong call can still corrupt Cubase's state or delete
objects. [insp.py](../tools/research/macos/insp.py) is a small Python client.

## Project access, selection and insert recovery

- Windows resolves interfaces individually. The shared session queries `IProjectInformation`.
  If `activeProject` is absent or returns null, only a validated count of one and a validated
  `projectAt(0)` can identify the project. An unknown project is an error.
- `get_selection` reads track flags and the project editor range on request on macOS, Windows x64
  and Windows Arm64EC. An empty range is null. A missing dependency puts `selection_range` in
  `unsupported`. Track selection sets and verifies native IDs. Named colors and part selection use
  the managed Project Logical Editor preset. Layout previews are bound to project, ordered inventory
  and request. The last saved palette comes from a bounded read of the CPR when requested.
  The live track color comes from the host, including on unsaved projects.
- The track toggle checks the selected track types in the project window at dispatch. The host command
  availability hint alone cannot distinguish an active track from a disabled one.
  Explicit state requests require a resolved disabled predicate. The macOS and Windows x64 generators derive
  its code pattern from the negated predicate in TrackNotDisabledFilter. Missing or ambiguous
  evidence leaves state null and blocks explicit activation only.
- set_insert changes a channel outside the project edit stack. A snapshot of exposed parameters cannot
  prove recovery of opaque plug-in state. The command catalogue can identify a MixConsole undo operation,
  but availability alone does not establish ownership of its next step. Never invoke a global undo
  as a substitute. Keep discard consent and lost recovery until the slot, parameter values, audio and
  intervening manual edit are verified for removal and replacement on both platforms (#105).

### Evidence limits for MixConsole history (#105)

[Steinberg's Cubase Pro 16 history documentation](https://www.steinberg.help/r/cubase-pro/16.0/en/cubase_nuendo/topics/mixconsole/mixconsole_undo_redo_parameter_c.html)
includes changes to insert plug-ins. Read automation is excluded and the history does not persist with the project.
The documentation does not specify whether a change made through the controller used by set_insert enters the
same stack, whether opaque plug-in data is restored, or whether the top entry identifies the originating client.

The project undo counter and fingerprints identify project edits. They do not identify a MixConsole entry.
For an empty slot, removing the newly added effect is reversible. For bypass, restoring the old switch is
reversible. For removal and replacement, reloading the same plug-in and matching its visible parameters is
insufficient evidence. A successful restoration would require a matching slot and identity, parameter and
bypass readback, and a comparison of the render before removal with the restored render.

#### Cubase Pro 16.0.5.174, macOS arm64, MCP c1085fc81ad0

In an empty project import a mono audio fixture on a new audio track. Use slot 1, set one parameter,
export bars 1 to 2 (2 seconds, stereo 48 kHz float32, no solo), then remove the effect or replace
it with Compressor with discard consent. Check the returned slot. Immediately run MixConsole History /
Undo MixConsole Step once. Poll get_inserts for the original class and bypass before reading parameters
and exporting again. The command was enabled even in the empty project. An executed response with code
zero can precede the actual change. In an earlier sequence with a separate intermediate export,
readback still showed the changed slot and the next render was silent. Do not retry undo blindly.

| Original effect | Setting | Writable parameters compared | RMS dBFS before / after removal undo / after replacement undo |
| --- | --- | ---: | --- |
| Steinberg DJ-Eq | MidGain −18.7 dB | 7 | −19.3 / −19.3 / −19.3 |
| Steinberg MonoDelay | Mix 89% | 12 | −30.9 / −30.9 / −30.9 |
| Waves OneKnob Filter Mono | Filter 2.6 | 3 | −17.0 / −17.0 / −17.0 |

The dry control measured −17.7 dBFS RMS and Compressor −20.1. In all six direct cases the slot,
class, bypass, writable IDs and normalized values matched. All analyze_audio fields except file
matched at the reported precision. This does not establish sample equality or opaque state equality.

After removing OneKnob, set_mixer moved the fader from 0 to −8 dB. Undo restored 0 dB and left
the slot empty. Repeating with Compressor and −5 dB left Compressor in place. In each isolated
case only a second undo restored OneKnob. Both edits came through MCP. No manual gesture or
Windows host was measured. The command exposes no entry identity or atomic conditional undo.
An independent fader change is enough to make automatic recovery unsafe. Keep recovery lost.
The scratch track was deleted and project identity, tracks, mixer, tempo, meter, markers, cursor
and locators matched their initial values.

The existing editControllerOf path validates VST3 IEditController. Its getState covers controller
state only. The processor has a separate IComponent state and may be a separate object. No current
MCP operation exposes a verified processor state round trip. A parameter replay cannot replace it.

### Range selection (#107)

[Range editing in Cubase Pro 16](https://www.steinberg.help/r/cubase-pro/16.0/en/cubase_nuendo/topics/range_editing/range_editing_c.html)
is distinct from event selection. The registered RangeMarker class describes a project marker. Locators/Get
returns transport limits. Neither identifies a selection made with the Range Selection tool. A command that
copies the selection to the locators would mutate the project and cannot serve as a read-only implementation.
The shared [native range reader](research/range-selection.md) follows the active document to its
arrangement editor. macOS uses the range accessor returning two doubles; Windows x64 uses
native TTime output objects and context conversion. Neither the event watcher nor project_summary
requests window data. Windows x64 and Arm64EC each have their own evidence, and both were
checked in a running Cubase.
