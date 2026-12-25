#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check Windows coverage of the generated macOS ABI catalog without a DAW.

This checks x64 dispatch names and catalog consistency, not live calling conventions.
Live tests verify behavior on the build being tested, without defining an allowlist.
"""
import re
import json
from pathlib import Path

# Features that Windows refuses for now, by their name in the diagnostics table of tools.cpp, with exactly the internals
# that have no Windows address yet. Everything else must be mapped. An entry goes once its internals are mapped.
KNOWN_GAPS = {}

SOURCE = Path(__file__).resolve().parents[2] / "source"


def table(source, name):
    match = re.search(r"\b" + name + r"(?:\[\])? (?:= )?\{(.*?)^\};", source, re.M | re.S)
    if not match:
        raise ValueError(f"Cannot read ABI table {name}")
    return match[1]


def keys(source, *names):
    return {key for name in names for key in re.findall(r'^\s*\{"([^"]+)",', table(source, name), re.M)}


def evidence():
    text = (SOURCE / "windows_x64_fingerprints.inc").read_text(encoding="utf-8")
    catalog = json.loads("".join(re.findall(r'R"WINABI\((.*?)\)WINABI"', text, re.S)))
    def validate(row):
        if isinstance(row, dict):
            if 'bytes' in row:
                data, mask = bytes.fromhex(row['bytes']), bytes.fromhex(row['mask'])
                if not data or len(data)!=len(mask) or 255 not in mask:
                    raise ValueError('Invalid or unanchored Windows fingerprint')
                if any(b & m != b for b,m in zip(data, mask)):
                    raise ValueError('Masked operands must be normalized before comparing fingerprints')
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


def check(catalog, shared, windows, project, tools):
    methods = keys(catalog, "kMethodDefs")
    patterns = keys(catalog, "kPatterns")
    declared = set(re.findall(r'constexpr Abi::Method \w+ \{"([^"]+)"', shared))
    if not methods or not patterns or methods != declared:
        raise ValueError(f"Shared method declarations differ from the catalog: {sorted(methods ^ declared)}")

    # Public interfaces retain their shared slots. Concrete objects require a
    # mapped slot, a signature-checked getter or an explicit Windows conversion.
    interfaces = {key for key in methods if key.startswith("I") and "::" in key}
    catalog_win = evidence()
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

    # Only macOS needs these search anchors. Every child they resolve must
    # have a Windows binding. A new direct dependency on an anchor must fail.
    anchors = {"MSwitchToVariation::apply", "VstPresetDropTarget::applyEffect", "VstPresetDropTarget::applyInstrument"}
    for anchor in anchors:
        children = set(re.findall(r'\{"([^"]+)", "' + re.escape(anchor) + '"', catalog))
        if not children or children - native or f'"{anchor}"' in project or f'"{anchor}"' in tools:
            raise ValueError(f"Check Windows implementation of {anchor}: {sorted(children - native)}")

    missing = (methods - interfaces - slots) | (patterns - native - anchors)
    for lookup, names in tables.items():
        callers = set(re.findall(r'Abi::' + lookup + r'\s*\(\s*"([^"]+)"', project + tools))
        missing.update(callers - names)
    for feature, names in KNOWN_GAPS.items():
        if names - missing:
            raise ValueError(f"No longer missing on Windows, remove from KNOWN_GAPS[{feature!r}]: {sorted(names - missing)}")
        # diagnostics must say that the feature is missing there
        row = re.search(r'\{"' + feature + r'", "[^"]*", \{[^}]*\},\s*\{([^}]*)\}', tools)
        if not row or names - set(re.findall(r'"([^"]+)"', row[1])):
            raise ValueError(f"The diagnostics feature {feature!r} does not name its internals")
        missing -= names
    if missing:
        raise ValueError("Missing Windows adapters: " + ", ".join(sorted(missing)))
    print(f"Windows x64 catalog coverage: {len(interfaces)} interface methods, {len(methods - interfaces)} concrete methods, "
          f"{len(patterns - anchors)} native dependencies and {len(anchors)} macOS-only lookup anchors. "
          f"Missing x64 declarations: {', '.join(sorted(KNOWN_GAPS)) or 'none'}. Live behavior requires separate tests.")


if __name__ == "__main__":
    check_runtime_policy()
    check(*((SOURCE / name).read_text(encoding="utf-8") for name in (
        "abi_fingerprints.inc", "cubase_abi.h", "windows_host.cpp", "project_api.cpp", "tools.cpp")))
