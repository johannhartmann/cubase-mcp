# Send and plug-in automation lanes (issues #57, #58): static findings, live plan

Status: verified live on Cubase 16.0.5.174 (arm64); reading and writing are implemented (sections at the end).
The rule stands: a slot is called only after it has been checked live with the debug tools.

## The IAutomation vtable (MAutomationNode, subobject at +0x110)

Primary vtable in the file at 0x3e603e8 (slots 0-2 are FUnknown):

| Slot | Address | What the code does | Use |
|---|---|---|---|
| 3 | 0x1003faad8 | returns `node->vfunc(0xf0)(0) + 0x10` | unknown |
| 4 | 0x1003fac94 | `trackFor(kind, create)`: kind 0..4 maps to parameter tags 0x401 (volume), 0x402 (pan), 0x403 (mute), 0x106a, 0x106b; the channel's `PDeviceNode` resolves the tag to (param id, owner device) via its vfunc +0x3a0; then `findLane(node, id, owner)` (0x1003f53ac), or `createLane` (0x1003f5540) | **in use** (kinds 0-2) |
| 5, 7 | 0x1003faddc, 0x1003faf1c | write through the channel device (vfuncs +0x2a0, +0x288) | unknown, mutating: avoid |
| 6, 8 | 0x1003fae7c, 0x1003fafbc | read through the channel device (+0x1e8, +0x1f0) | unknown |
| 9, 10 | | setRead / isRead | in use |
| 11 | 0x1003fb5f4 | creates a `PPlugAutomationNode` for a plug-in (0x100446290) and adds it | mutating: avoid |
| 12 | 0x1003fb6e0 | `(FUID*)`: finds the `PPlugAutomationNode` whose id (0x100446c80: node+0x250 → vfunc +0x28 → FUID object, data at +8/+0x10) equals the argument; returns its interface (+0x248) | candidate: plug-in automation node |
| 13 | 0x1003fb9bc | `(FUID*, ParamID, create)`: the same search, then `0x1003fb8d8(plugNode, id, create)`: the lane whose param id (+0x170) matches, or a new one (0x1003f5540); returns IAutomationTrack (+0x160) | **candidate for plug-in lanes (#57)** |
| 14 | 0x1003fbc0c | `(FUID*)`: removes that plug-in's automation node | mutating: avoid |

A secondary interface at +0x118 of the node (its vtable at 0x3e60470; the thunk adjusts by -0x118) has one method, slot 3 = 0x1003fad00:
`(const char* device, ParamID id, create)`. It finds the lane by (param id, device node found by name under the
channel's PDeviceNode via 0x103237354), creating the device's automation entry and the lane on request.
**Candidate for send lanes**, if the sends are named sub-devices of the channel.

A lane (`MAutomationTrackEvent`, 0x3a0 bytes) stores its param id at +0x170 and returns its device entry with
vfunc +0x540.

## What must be checked live (debug tools on, scratch project, nothing saved)

1. Interface identity: query the secondary interface's IID on a track's IAutomation (`debug_inspect`, list the
   interfaces of the object), and name it from [the interface observations](../../interfaces/evidence/observations.json).
   **Checked live 2026-12-16:** `ITrack::automation` of an audio track returns a `MAutomationNode`; RTTI names
   `IAutomation2`/`IAutomation` at +0x110 (vtable 0x3e603e8) and `IAutomationEx` at +0x118 (vtable 0x3e60470), both
   vtables as found statically. The secondary interface is `IAutomationEx`. No unknown slot was called.
2. Plug-in FUID: with an insert loaded, read the lanes Cubase creates when a plug-in parameter is automated by hand
   (Write on, move a knob), then read node+0x250 → +0x28 of its `PPlugAutomationNode`: is the FUID the class id or an
   instance id? Two instances of the same plug-in on one channel decide it.
3. Call slot 13 with `create = 0` only, for a parameter the user automated by hand: does it return that lane?
   Points must read back through the existing `pointsOf`.
4. Only then `create = 1` on a scratch track: a new lane, its undo behavior (lane creation is no undo step for
   volume), visibility in the project window, playback (the R button: `readEnable`).
5. Sends: the device names below the channel's `PDeviceNode` (debug_inspect walk), then the secondary interface with
   `create = 0` on a send automated by hand.

### Live results, 2026-12-16 (steps 2, 3, 5; hand-written automation, nothing called but known slots)

Track A57: DJ-Eq in insert slots 1 and 2, send 1 to an FX channel. Written by hand: MidGain in both DJ-Eqs, HiGain in
slot 1, the level of send 1.

* **No `PPlugAutomationNode` exists** for these lanes: none of the 46 children (count at IAutomation+0x28, array at
  +0x30, as slot 12 iterates them) has bit 5 of the byte at +0x110. Slots 12/13 would find nothing, so they are not
  needed (and were not called). Step 3 is moot for VST3 inserts on this build.
* The children are **`MAutomationTrack` entries, one per device of the channel**: the channel itself, quick controls,
  input filter, panners, the EQ, 8+ send slots (`ASendSlot`) and one per automated plug-in instance
  (`VstCtrlInternalEffect`, appended when its first lane is written). The owner device is at entry+216.
* **The lanes are the node's list** (`MAutomationTrackEvent`): head at node+176, tail at node+184, next at lane+16,
  previous at lane+24. Per lane: entry (`MAutomationTrack`) at +80, tag at +0x170 (uint32), current normalized value
  at +0x178 (double).

| Lane | Tag | Owner (entry+216) |
|---|---|---|
| volume | 0x401 | `VSTAudioChannel` |
| DJ-Eq slot 1 MidGain (param_id 1) | 0x106a | `VstCtrlInternalEffect` of slot 1 |
| DJ-Eq slot 2 MidGain (param_id 1) | 0x106a | `VstCtrlInternalEffect` of slot 2 |
| DJ-Eq slot 1 HiGain (param_id 2) | 0x106b | `VstCtrlInternalEffect` of slot 1 |
| send 1 level | 0x1001 | `ASendSlot` of send 1 |

* **Plug-in lanes are per instance** (step 2): two DJ-Eqs give two entries with different owners and the same tag. A
  plug-in lane is identified by (owner = the slot's `VstCtrlInternalEffect`, tag); no FUID is involved.
* The plug-in tag is **0x1069 + the VST3 param id**: id 1 → 0x106a, id 2 → 0x106b, and DJ-Eq HiCut (index 5,
  param_id 11) → 0x1074 (2026-12-17; index would have given 0x106e).
* **Sends** (step 5): the send level lane is tag 0x1001 with the send's `ASendSlot` as owner; the secondary interface
  (`IAutomationEx`) is not needed to find it.
* Reading needs no unknown call: walk the list, match owner and tag. The owner objects are reachable by RTTI as for
  instrument parameters (an insert's effectType → `APluginSlot` → `VstCtrlInternalEffect`; a send's values →
  `ASendSlot`). Every lane checked (volume, plug-in, send) has `IAutomationTrack` at lane+0x160 with the same vtable
  (0x3e60170), so the existing `pointsOf` applies. Creating lanes (step 4) stays open.

If any step differs from the expectation, the target stays read-only as today (`list_automation_targets` already
lists sends and plug-in parameters with their identity).

## Implemented (2026-12-17): reading

`get_automation` with a send or plug-in `target` finds the lane by (owner, tag) as above and reads its points with
`pointsOf`; `list_automation_targets` gives `lane` and `points` per send and parameter; `get_plugin_params` marks
parameters with a lane `automated: true` and reports `automation_read`; `watch_sound check` notes when a changed
parameter has a lane while R is on. Checked live on a fresh project: lanes recorded by Cubase itself (W on, then
`set_plugin_params` / `set_send` during playback, all through MCP) are found with the right points, send values in dB,
plug-in values as the plug-in's text. Creating and writing these lanes (step 4) stays open, so `write_automation`
still refuses them.

The track's W button is the channel's `writeEnable` Binding value (next to `readEnable`, the R button); `set_mixer
automation_write` switches it with the edit protocol. With W on, values changed through MCP during playback
(`set_send`, `set_plugin_params`) are recorded by Cubase itself as automation, which the live suite now uses
(`automation_write_switch`) to make send and plug-in lanes without a click.

## Implemented (2026-12-17): creating and writing

`IAutomationEx` slot 3 (0x1003fad00) is `laneFor (const char* path, ParamID tag, int32 create)`: it calls
0x1003f71d0 (node, tag, path), which takes the channel device (first entry's owner through its vfunc +0xe8), resolves
the path below it with 0x103237354 (components split at `\` or 0xb4, each a child by name through the device's
vfunc +0xf0) and finds the lane by (tag at +0x170, device) with 0x1003f53ac; with create set, 0x1003f7540 makes it.
It returns the lane's `IAutomationTrack` (+0x160) or nullptr.

A device's path is what its vfunc +0xe8 (0x103237290) builds: the parent's path (parent at +0x30), a backslash, its
name (`Steinberg::String` at +0x18: buffer at +0x20, length in the low 30 bits of +0x28, bit 30 = UTF-16). Read live:

| Device | Path below the channel |
|---|---|
| send 1, send 2 (`ASendSlot`) | `Sends\Slot`, `Sends\Slot 2` |
| DJ-Eq in insert 1 (`VstCtrlInternalEffect`) | `Inserts\Slot\B023870608424FABBCF5516BB15FF0EE-0` |
| channel strip EQ (`VstCtrlEQ`) | `Strips\Slot 3\297BA567D83144E1AE921DEF07B41156-91` |

Checked live on a scratch track (debug_inspect, then through `write_automation`): `create = 0` returns nullptr while
there is no lane, `create = 1` makes it, `create = 0` afterwards returns the same lane; the lane shows up in the node's
list with the expected owner and tag (`Sends\Slot`, 0x1001; the DJ-Eq path, 0x1074 for HiCut), is named by Cubase
("X57 - Send-Effekte:1- X57fx - Pegel", "1 - DJ-Eq - HiCut"), and its points written through the lane's edit
context are played back (live suite `send_plugin_lanes`: a MorphFilter cutoff lane changes the render by 8 LU; the
revert removes both lanes). MCP for Cubase reads the path from the devices, never composes it, and takes a created lane
only when the list walk finds it by owner and tag.
