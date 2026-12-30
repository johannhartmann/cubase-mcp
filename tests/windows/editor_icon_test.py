# SPDX-License-Identifier: Apache-2.0
"""Catch stale Windows editor artwork after incremental builds."""
from pathlib import Path
import struct
import sys


def check_icon(module: Path) -> None:
    icon = (Path(__file__).resolve().parents[2] / "packaging/icons/Cubase-MCP.ico").read_bytes()
    binary = module.read_bytes()
    # RC stores the individual ICO images as separate RT_ICON resources.
    reserved, kind, count = struct.unpack_from("<HHH", icon)
    if reserved or kind != 1 or not count:
        raise ValueError("Invalid editor icon")
    for index in range(count):
        size, offset = struct.unpack_from("<8xII", icon, 6 + 16 * index)
        if not size or offset + size > len(icon) or icon[offset:offset + size] not in binary:
            raise ValueError(f"{module.name} is missing current icon image {index + 1} of {count}")


if __name__ == "__main__":
    check_icon(Path(sys.argv[1]))
