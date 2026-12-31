#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check Windows coverage of the generated macOS ABI catalog without a DAW.

This checks the dispatch names and the consistency of the x64 and Arm64EC catalogs, not live calling conventions.
Live tests verify behavior on the build being tested, without defining an allowlist.
"""
import re
import json
from pathlib import Path

# Features that Windows refuses for now, by their name in the diagnostics table of tools.cpp, with exactly the internals
# that have no Windows address yet. Everything else must be mapped. An entry goes once its internals are mapped.
KNOWN_GAPS = {"x64": {}, "arm64ec": {}}

# Optional editor-range data is reported separately in get_selection.unsupported.
# Each architecture needs its own native evidence. A name listed here must be removed
# as soon as that evidence exists, rather than silently permitting new gaps.
EDITOR_COMMON = {"UDesktop::firstDocument", "UWindow::controller", "UWindow::nextDocument",
                 "GEditController::editor", "PArrangeController::document", "PArrangeController::viewer",
                 "MTimeView::selection", "PRangeSelection::isEmpty"}
WINDOWS_RANGE = {"PRangeSelection::readTimes", "Transport::TTime::constructSeconds", "Transport::TTime::destroy",
                 "Transport::TTime::size", "Transport::TTime::value", "Transport::TTime::format", "Transport::TTime::scale"}
# Without a native disabled predicate, layout reports active=null and refuses
# explicit state changes. Never reuse the x64 predicate on Arm64EC.
ACTIVATION = "MTrackEvent::isDisabled"
OPTIONAL_GAPS = {"x64": set(), "arm64ec": {ACTIVATION}}

SOURCE = Path(__file__).resolve().parents[2] / "source"


def table(source, name):
    match = re.search(r"\b" + name + r"(?:\[\])? (?:= )?\{(.*?)^\};", source, re.M | re.S)
    if not match:
        raise ValueError(f"Cannot read ABI table {name}")
    return match[1]


def keys(source, *names):
    return {key for name in names for key in re.findall(r'^\s*\{"([^"]+)",', table(source, name), re.M)}


def evidence(arch):
    text = (SOURCE / f"windows_{arch}_fingerprints.inc").read_text(encoding="utf-8")
    catalog = json.loads("".join(re.findall(r'R"WINABI\((.*?)\)WINABI"', text, re.S)))
    # An A64 method can be a lone jump, which matches any other jump: only two neighbours in the table tell which one it is.
    stubs = [n for n, row in enumerate(catalog["fingerprints"]) if arch == "arm64ec" and row == {"bytes": "00000014", "mask": "000000fc"}]
    for rows in catalog["methods"].values():
        for row in rows:
            if row["pattern"] in stubs and len(row["anchors"]) < 2 or any(n in stubs for _, n in row["anchors"]):
                raise ValueError("A lone jump needs two neighbours and cannot be one")
    def stub(row):
        return any(row is catalog["fingerprints"][n] for n in stubs)
    def validate(row):
        if isinstance(row, dict):
            if 'bytes' in row:
                data, mask = bytes.fromhex(row['bytes']), bytes.fromhex(row['mask'])
                if not data or len(data)!=len(mask) or (255 not in mask and not stub(row)):
                    raise ValueError('Invalid or unanchored Windows fingerprint')
                if any(b & m != b for b,m in zip(data, mask)):
                    raise ValueError('Masked operands must be normalized before comparing fingerprints')
                if arch == 'arm64ec' and (len(data) % 4 or not (stub(row) or any(mask[i:i + 4] == b'\xff' * 4 for i in range(0, len(mask), 4)))):
                    raise ValueError('Arm64EC evidence needs whole instructions, one of them unmasked')
            if arch == 'arm64ec' and 'decode' not in row and (row.get('kind') in ('value', 'relative') or 'base' in row and 'kind' not in row):
                raise ValueError('An Arm64EC operand must name the instruction form that holds it')
            if arch == 'x64' and 'decode' in row:
                raise ValueError('An x64 operand has no A64 instruction form')
            if any(k in row for k in ('rva', 'timestamp', 'image_size', 'version')):
                raise ValueError('Runtime catalog must not contain reference addresses or build gates')
            for value in row.values(): validate(value)
        elif isinstance(row, list):
            for value in row: validate(value)
    validate(catalog)
    return catalog


def check_runtime_policy():
    source = (SOURCE / "windows_resolver.cpp").read_text(encoding="utf-8")
    if re.search(r'build\s*\(\s*\)\s*\.\s*(version|uuid)', source) or "TimeDateStamp" in source:
        raise ValueError("Build identity must not gate runtime resolution")
    for name in ("windows_host.cpp", "windows_resolver.cpp"):
        code = (SOURCE / name).read_text(encoding="utf-8")
        if "windows_profile" in code or re.search(r'\bprofiles?\s*\(', code):
            raise ValueError("Fixed Windows profile returned: " + name)


def check_same_names():
    """What one architecture knows and the other does not must be a known gap."""
    x64, arm = evidence("x64"), evidence("arm64ec")
    for part in ("patterns", "methods"):
        gaps = {arch: set().union(*KNOWN_GAPS[arch].values()) | OPTIONAL_GAPS[arch] for arch in KNOWN_GAPS}
        difference = (set(x64[part]) - set(arm[part]) - gaps["arm64ec"]) | (set(arm[part]) - set(x64[part]) - gaps["x64"])
        if difference:
            raise ValueError(f"Only one Windows architecture has these {part}: {sorted(difference)}")
    for name in set(x64["patterns"]) & set(arm["patterns"]):
        if x64["patterns"][name]["result"] != arm["patterns"][name]["result"]:
            raise ValueError(f"{name} is code, data or a field on one architecture and something else on the other")


def check(arch, catalog, shared, windows, project, tools):
    methods = keys(catalog, "kMethodDefs")
    patterns = keys(catalog, "kPatterns")
    declared = set(re.findall(r'constexpr Abi::Method \w+ \{"([^"]+)"', shared + project))
    if not methods or not patterns or methods != declared:
        raise ValueError(f"Shared method declarations differ from the catalog: {sorted(methods ^ declared)}")

    # Public interfaces retain their shared slots. Concrete objects require a
    # mapped slot, a signature-checked getter or an explicit Windows conversion.
    interfaces = {key for key in methods if key.startswith("I") and "::" in key}
    catalog_win = evidence(arch)
    if not any(row['type']=='Steinberg::MRoot' for row in catalog_win['methods']['MTrackEvent::node']):
        raise ValueError('Track insertion also needs the project-root node accessor')
    slots = set(catalog_win["methods"]) | keys(windows, "secondary")
    slots.update({"VSTVolumeValue::dbToPosition", "VSTVolumeValue::positionToDb"})
    tables = {lookup: {key for key, value in catalog_win["patterns"].items() if value["result"] == kind}
              for lookup, kind in (("function", "code"), ("field", "field"), ("dataRef", "data"))}
    # A name alone is insufficient if the shared caller uses a different
    # resolver. Windows redirects the metronome reference to executable code.
    redirects = set(re.findall(r'id\) == "([^"]+)"\) return function \(id\);', windows))
    tables["dataRef"].update(redirects & tables["function"])
    tables["dataRef"].add("TMetronomeController::create")
    # Two macOS operations have a different native implementation on Windows.
    if "Abi::activeChainCommand (" in project and "MPlayOrderChangeActiveListCommand::create" in tables["function"]:
        tables["function"].add("MPlayOrderChangeActiveListCommand::MPlayOrderChangeActiveListCommand")
    if '"IController::subController"' in project and '"chordtracksettings"' in project:
        tables["field"].add("PTrackController::chordTrackSettings")
    native = set().union(*tables.values())
    available = native | slots
    stale = OPTIONAL_GAPS[arch] & available
    if stale:
        raise ValueError(f"Remove resolved optional {arch} gaps: {sorted(stale)}")
    if ACTIVATION not in OPTIONAL_GAPS[arch] and ACTIVATION not in tables["function"]:
        raise ValueError(f"Missing native Windows {arch} activation predicate")
    if (EDITOR_COMMON | WINDOWS_RANGE) - available - OPTIONAL_GAPS[arch]:
        raise ValueError(f"Incomplete Windows {arch} editor-range adapter")
    if 'Abi::windowsRangeSeconds (' not in project or 'r["unsupported"].push_back ("selection_range")' not in tools:
        raise ValueError("Editor range must use its Windows adapter and report missing data explicitly")

    # Only macOS needs these search anchors. Every child they resolve must
    # have a Windows binding. A new direct dependency on an anchor must fail.
    anchors = {"MSwitchToVariation::apply", "VstPresetDropTarget::applyEffect", "VstPresetDropTarget::applyInstrument"}
    for anchor in anchors:
        children = set(re.findall(r'\{"([^"]+)", "' + re.escape(anchor) + '"', catalog))
        if not children or children - native or f'"{anchor}"' in project or f'"{anchor}"' in tools:
            raise ValueError(f"Check Windows implementation of {anchor}: {sorted(children - native)}")

    # macOS returns two doubles directly; Windows uses native TTime output objects.
    apple_editor = {"ActiveDocument::nextWindowOffset", "EditorAccessor::rangeSeconds"}
    missing = (methods - interfaces - slots) | (patterns - native - anchors - apple_editor)
    for lookup, names in tables.items():
        callers = set(re.findall(r'Abi::' + lookup + r'\s*\(\s*"([^"]+)"', project + tools))
        missing.update(callers - names)
    missing -= apple_editor | OPTIONAL_GAPS[arch]
    for feature, names in KNOWN_GAPS[arch].items():
        if names - missing:
            raise ValueError(f"No longer missing on Windows, remove from KNOWN_GAPS[{arch!r}][{feature!r}]: {sorted(names - missing)}")
        # diagnostics must say that the feature is missing there
        row = re.search(r'\{"' + feature + r'", "[^"]*", \{[^}]*\},\s*\{([^}]*)\}', tools)
        if not row or names - set(re.findall(r'"([^"]+)"', row[1])):
            raise ValueError(f"The diagnostics feature {feature!r} does not name its internals")
        missing -= names
    if missing:
        raise ValueError(f"Missing Windows {arch} adapters: " + ", ".join(sorted(missing)))
    print(f"Static Windows {arch} binding inventory: {len(interfaces)} interface methods, {len(methods - interfaces)} concrete methods, "
          f"{len(patterns - anchors)} native dependencies and {len(anchors)} macOS-only lookup anchors. "
          f"Known mapping gaps: {sorted(KNOWN_GAPS[arch])}; optional gaps: {sorted(OPTIONAL_GAPS[arch])}. "
          "Runtime support requires the DLL and live tests.")


if __name__ == "__main__":
    check_runtime_policy()
    check_same_names()
    sources = [(SOURCE / name).read_text(encoding="utf-8") for name in (
        "abi_fingerprints.inc", "cubase_abi.h", "windows_host.cpp", "project_api.cpp", "tools.cpp")]
    sources[-1] += "\n" + "\n".join(path.read_text(encoding="utf-8") for path in sorted(SOURCE.glob("tool_*.cpp")))
    for arch in KNOWN_GAPS:
        check(arch, *sources)
