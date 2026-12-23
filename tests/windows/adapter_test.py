#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check Windows coverage of the generated macOS ABI catalog without a DAW.

This checks dispatch names, not machine code. Live tests verify targets, calling
conventions and behavior against the supported Cubase build.
"""
import re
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


def check_profiles(x64, arm64ec):
    """Every address of the x64 Cubase has its counterpart in the Arm64EC one, so no feature is missing on one only."""
    for name in ("functions", "resources", "checkedSlots"):
        entries = re.compile(r'\{"([^"]+)",\s*(?:0x[0-9a-fA-F]+\}|\{(\d+),)')
        here, there = (dict(entries.findall(table(source, name))) for source in (x64, arm64ec))
        if not here or here != there:
            raise ValueError(f"Windows profiles differ in {name}: {sorted(set(here.items()) ^ set(there.items()))}")


def check(catalog, shared, windows, project, tools):
    methods = keys(catalog, "kMethodDefs")
    patterns = keys(catalog, "kPatterns")
    declared = set(re.findall(r'constexpr Abi::Method \w+ \{"([^"]+)"', shared))
    if not methods or not patterns or methods != declared:
        raise ValueError(f"Shared method declarations differ from the catalog: {sorted(methods ^ declared)}")

    # Public interfaces retain their shared slots. Concrete objects require a
    # mapped slot, a signature-checked getter or an explicit Windows conversion.
    interfaces = {key for key in methods if key.startswith("I") and "::" in key}
    slots = keys(windows, "checkedSlots", "secondary")
    slots.update(re.findall(r'\{"([^"]+)",\s*\d+\}', table(windows, "bindingSlots")))
    nodes = windows.split("static int nodeSlot (", 1)[1].split("\n}", 1)[0]
    slots.update(re.findall(r'id == "([^"]+)"', nodes))
    if "Abi::windowsVolume (" in project and "VSTVolumeValue::positionToGain" in slots:
        slots.update({"VSTVolumeValue::dbToPosition", "VSTVolumeValue::positionToDb"})

    tables = {lookup: set(re.findall(r'\{"([^"]+)",\s*0x[0-9a-fA-F]+\}', table(windows, name)))
              for lookup, name in (("function", "functions"), ("field", "fields"), ("dataRef", "resources"))}
    # A name alone is insufficient if the shared caller uses a different
    # resolver. Windows redirects the metronome reference to executable code.
    redirects = set(re.findall(r'id\) == "([^"]+)"\) return function \(id\);', windows))
    tables["dataRef"].update(redirects & tables["function"])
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
    print(f"Windows ABI coverage: {len(interfaces)} interface methods, {len(methods - interfaces)} concrete methods, "
          f"{len(patterns - anchors)} native dependencies and {len(anchors)} macOS-only lookup anchors. "
          f"Not on Windows yet: {', '.join(sorted(KNOWN_GAPS)) or 'nothing'}.")


if __name__ == "__main__":
    check_profiles(*((SOURCE / name).read_text(encoding="utf-8") for name in ("windows_host.cpp", "windows_arm64ec.h")))
    check(*((SOURCE / name).read_text(encoding="utf-8") for name in (
        "abi_fingerprints.inc", "cubase_abi.h", "windows_host.cpp", "project_api.cpp", "tools.cpp")))
