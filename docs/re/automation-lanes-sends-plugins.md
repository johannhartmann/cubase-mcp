# Send and plug-in automation lanes (issues #57, #58): static findings, live plan

Status: static analysis of Cubase 16.0.5.174 (arm64), **not verified live**. Nothing here is called by cubase-mcp yet.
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
   interfaces of the object), and name it from `iid_names.txt`.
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

If any step differs from the expectation, the target stays read-only as today (`list_automation_targets` already
lists sends and plug-in parameters with their identity).
