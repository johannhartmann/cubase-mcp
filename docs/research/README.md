# Cubase interface research

## Scope and methods

MCP for Cubase implements the connection between an MCP client and a running instance of Cubase.
The research goal is interoperability. We identify the interfaces a particular operation requires,
the arguments they accept, the lifetime of returned objects and the behavior visible in Cubase.
The extension calls the host to perform project operations. It does not implement a replacement for Cubase.

Start with the [public SDK declarations](../sdk-integration.md). For undocumented interfaces,
the work included observing live objects and calls, examining type information, and disassembling
or decompiling selected routines to understand calling conventions and object layouts.
The [technical notes](../internals.md) distinguish static findings from behavior checked in Cubase.
The [compatibility guide](../robustness.md) explains how the extension identifies methods across builds.

The research scripts run separately from the plug-in and are excluded from release packages.
The extension uses the resulting interface declarations and compatibility data at runtime.

## Maintaining the ABI catalogs

| Platform | Location | Purpose |
|---|---|---|
| macOS arm64 | [tools/abi/macos](../../tools/abi/macos/) | The fingerprint and variant generators share the Mach-O reader in `abi_scan.py`. |
| Windows x64 and Arm64EC | [tools/abi/windows](../../tools/abi/windows/) | `gen_windows_abi.py` selects the architecture. The two field scripts produce candidates for manual review. See the [Windows guide](../windows.md). |

Reference locations apply to the particular images studied. The runtime validates dependencies independently.
The Windows reference manifest lives beside its generators. Generated catalogs stay in `source/`.

## Manual macOS research

The [research helpers](../../tools/research/macos/) use Python 3. Static queries use radare2 on a thin arm64 image.
The decompiler also needs r2ghidra. The interface command and [insp.py](../../tools/research/macos/insp.py)
require an explicitly enabled [debug client connection](../internals.md#8-debug-tools) and a matching image.
Use `--image PATH` before the subcommand to override the default `cubase_arm64`.

| Former helper | Current entry point | Scope |
|---|---|---|
| `tiscan.py` | `rtti.py derived NAME ...` | Classes derived from a named interface |
| `vtslot.py` | `rtti.py slot ADDRESS ...` | Reverse lookup of the class and slot for a table entry |
| `dec.py` | `decompile.py functions LABEL:RVA ...` | Individual functions |
| `ifdec.py` | `decompile.py interface BASE OFFSET COUNT LABEL` | Cubase 16 interface methods. BASE is hexadecimal, OFFSET and COUNT are decimal. |
| `iids2.py` | Retired | Used a fixed initialiser range in one specific binary. The original is available in Git history. |

The manual RTTI reader handles section mappings and chained rebases. The ABI generator uses the static
pointer layout of its reference image. Keep the two readers separate when changing either assumption.
The other helpers retain their names and arguments. `qiscan.py` lists interface queries, `xref.py` finds
address references and `strrefs.py` lists referenced strings.

## Interface evidence

The [observed IDs and class mappings](../../interfaces/evidence/observations.json) supply the historical section of the
[interface index](../interface-index.md) and the [SDK audit](../../scripts/audit_steinberg_sdk.py).
They let maintainers spot newly published SDK declarations, including matches for previously unnamed IDs.
Only reviewed entries in [registry.json](../../interfaces/registry.json) drive header generation.
A matching ID alone does not establish that a host class and an interface are interchangeable.

## Research notes

- [Project editor range selection](range-selection.md)
- [Native project-rate mixdown](audio-export.md)
- [Lyrics on notes](lyrics.md)
- [Project saves and copies](save-project.md)
- [Take previews and track versions](track-versions.md)
- [Automation lanes for sends and plug-ins](automation-lanes-sends-plugins.md)
- [Chord tracks, Expression Maps and the arranger](native-chords-articulations-arranger.md)

These notes describe particular builds and experiments. For current support, see the
[compatibility matrix](../compatibility.md#cubase-15-and-16).
