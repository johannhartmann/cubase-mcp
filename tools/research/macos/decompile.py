# SPDX-License-Identifier: Apache-2.0
"""Shared front end for the former dec.py and ifdec.py helpers."""
import argparse
from pathlib import Path
import re
import subprocess


DECLARATION = re.compile(
    r"\s*(u?long|int|uint|char|bool|code|uchar|int64_t|uint64_t|ulong|float|double|short|ushort)\b[^=(]*;\s*$"
)


def decompile(image, rva):
    address = 0x100000000 + int(rva, 16)
    return subprocess.run(
        ["r2", "-q", "-e", "scr.color=0", "-e", "bin.relocs.apply=true",
         "-c", f"af @ {address:#x}; pdg @ {address:#x}", str(image)],
        capture_output=True, text=True, check=True,
    ).stdout


def interface(args):
    from insp import I

    def slots(address, count):
        handle = I(action="adopt", address=hex(address))["handle"]
        return I(action="vtable", handle=handle, first=0, count=count)["slots"]

    primary = {s["slot"]: s.get("rva") for s in slots(args.base, 400)}
    for entry in slots(args.base + args.offset, args.count)[3:]:
        if entry.get("image") != "Cubase 16":
            break
        code = decompile(args.image, entry["rva"])
        match = re.search(r"\(\*\*\(\*\(arg1 \+ -(0x[0-9a-f]+)\) \+ (0x[0-9a-f]+)\)\)\(\);", code)
        if match and int(match.group(1), 16) == args.offset:
            slot = int(match.group(2), 16) // 8
            target = primary.get(slot)
            if target:
                print(f"[thunk -> primary slot {slot} rva {target}]")
                code = decompile(args.image, target)
        print(f"===== {args.label}.{entry['slot']} rva {entry['rva']}")
        lines = [line for line in code.splitlines() if line.strip() and not DECLARATION.match(line)]
        print("\n".join(lines[:45]))


def hexadecimal(value):
    return int(value, 16)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=Path("cubase_arm64"))
    commands = parser.add_subparsers(dest="command", required=True)
    functions = commands.add_parser("functions")
    functions.add_argument("functions", metavar="LABEL:RVA", nargs="+")
    live = commands.add_parser("interface", help="Uses the live debug client")
    live.add_argument("base", type=hexadecimal)
    live.add_argument("offset", type=int)
    live.add_argument("count", type=int)
    live.add_argument("label")
    args = parser.parse_args()
    if args.command == "interface":
        interface(args)
    else:
        for spec in args.functions:
            label, rva = spec.split(":")
            print(f"===== {label} {0x100000000 + hexadecimal(rva):#x}")
            print(decompile(args.image, rva))


if __name__ == "__main__":
    main()
