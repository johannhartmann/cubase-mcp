# SPDX-License-Identifier: Apache-2.0
"""Manual RTTI queries for macOS arm64 images, including chained rebases."""
import argparse
from collections import defaultdict
from pathlib import Path
import struct
import subprocess


def target(word):
    value = word & 0xFFFFFFFFF
    return value if value >= 0x100000000 else value + 0x100000000


class Image:
    """The research reader maps section offsets and handles encoded pointers."""

    def __init__(self, path):
        self.data = path.read_bytes()
        self.sections = []
        output = subprocess.run(["r2", "-q", "-c", "iS", str(path)],
                                capture_output=True, text=True, check=True).stdout
        for line in output.splitlines():
            parts = line.split()
            if len(parts) >= 6 and parts[0].isdigit():
                try:
                    offset, size, address = (int(field, 16) for field in parts[1:4])
                except ValueError:
                    continue
                self.sections.append((offset, size, address, parts[-1]))
        if not self.sections:
            raise ValueError("No sections found in the radare2 output")

    def address(self, offset):
        for start, size, base, _ in self.sections:
            if start <= offset < start + size:
                return base + offset - start

    def offset(self, address):
        for start, size, base, _ in self.sections:
            if base <= address < base + size:
                return start + address - base

    def word(self, address, signed=False):
        pos = self.offset(address)
        if pos is None or pos + 8 > len(self.data):
            return None
        return struct.unpack_from("<q" if signed else "<Q", self.data, pos)[0]

    def name(self, typeinfo):
        word = self.word(typeinfo + 8)
        if not word:
            return None
        pos = self.offset(target(word))
        if pos is None:
            return None
        end = self.data.find(b"\0", pos, pos + 300)
        raw = self.data[pos:end] if end >= 0 else b""
        if raw.startswith(b"N") and all(32 <= c < 127 for c in raw):
            return raw.decode("ascii")

    def derived(self, names):
        refs = defaultdict(list)
        for start, size, base, section in self.sections:
            if "__DATA" not in section and "__const" not in section:
                continue
            if "__TEXT.__const" in section or "cstring" in section:
                continue
            for i in range(0, min(size, len(self.data) - start) - 7, 8):
                word = struct.unpack_from("<Q", self.data, start + i)[0]
                if word:
                    refs[target(word)].append(base + i)
        for name in names:
            pos = self.data.find(b"\0" + name.encode() + b"\0")
            address = self.address(pos + 1) if pos >= 0 else None
            if address is None:
                print(name, "not found")
                continue
            types = [p - 8 for p in refs[address]]
            print("==", name, "string", hex(address), "typeinfos", [hex(t) for t in types])
            for ti in types:
                for ref in refs[ti]:
                    # Single inheritance at +16, multiple inheritance from +24.
                    for delta in (16, *range(24, 137, 16)):
                        candidate = self.name(ref - delta)
                        if candidate and len(candidate) < 200:
                            print("   derived:", candidate, "ti", hex(ref - delta))
                            break

    def slot(self, address):
        for back in range(8, 8 * 600, 8):
            pos = address - back
            word = self.word(pos)
            if not word:
                continue
            name = self.name(target(word))
            top = self.word(pos - 8, signed=True)
            if name and len(name) > 2 and top is not None and -100000 < top <= 0:
                table = pos + 8
                print(hex(address), "class", name, "offset_to_top", top,
                      "vtable", hex(table), "slot", (address - table) // 8)
                return
        print(hex(address), "not found")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=Path("cubase_arm64"))
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("derived").add_argument("names", nargs="+")
    commands.add_parser("slot").add_argument("addresses", nargs="+", type=lambda s: int(s, 16))
    args = parser.parse_args()
    image = Image(args.image)
    if args.command == "derived":
        image.derived(args.names)
    else:
        for address in args.addresses:
            image.slot(address)


if __name__ == "__main__":
    main()
