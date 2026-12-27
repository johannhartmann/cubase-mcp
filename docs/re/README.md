# Cubase interface research

The scripts below target **macOS arm64**. Their addresses and instruction patterns are specific to
that platform. For Windows x64, see the [host adapter](../../source/windows_host.cpp),
[Windows build and live checks](../windows.md) and [adapter coverage test](../../tests/windows/adapter_test.py).
The coverage test matches interfaces across platforms. Live tests check their behavior in Cubase.

## Research notes

- [Project editor range selection](range-selection.md)
- [Native project-rate mixdown](audio-export.md)
- [Project saves and copies](save-project.md)
- [Take previews and track versions](track-versions.md)
- [Automation lanes for sends and plug-ins](automation-lanes-sends-plugins.md)
- [Chord tracks, Expression Maps and the arranger](native-chords-articulations-arranger.md)

These notes describe particular builds and experiments. For current support, see the
[compatibility matrix](../compatibility.md#cubase-15-and-16).

## macOS scripts

Helpers used to work out the interfaces in [../internals.md](../internals.md). They need
[radare2](https://github.com/radareorg/radare2) (`r2`, with r2ghidra for `pdg`) and Python 3, and work on the
arm64 slice of the Cubase executable, extracted with
`lipo "Cubase 16.app/Contents/MacOS/Cubase 16" -thin arm64 -output cubase_arm64`.

| Script | Purpose |
|---|---|
| `iids2.py` | Extract FUIDs (interface IDs) from a bundle's `__mod_init_func` initialisers |
| `qiscan.py` | Find `queryInterface` call sites and the IIDs they ask for |
| `tiscan.py` | Find classes that derive from given interfaces via RTTI |
| `vtslot.py` | Resolve vtable slots of a class to function addresses |
| `xref.py` | ADRP+ADD/LDR cross references to addresses, without a full r2 analysis |
| `strrefs.py` | Strings referenced from a code range |
| `dec.py` | Decompile functions by address with r2ghidra |
| `ifdec.py` | Decompile every method of a live interface (uses the debug tools) |
| `insp.py` | Python client for `debug_inspect` (the debug tools must be enabled) |

Data files:

- `iid_names.txt`: IIDs of Cubase interfaces with their names (from the live `FUID` globals)
- `hostclasses_named.txt`: the 253 classes `IHostClasses::createInstance` can create, with their interfaces

Several scripts contain addresses for Cubase 16.0.5.174 and need adjusting for other builds.
