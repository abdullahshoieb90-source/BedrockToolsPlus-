#!/usr/bin/env python3
"""Feed the prologue reader every window of real AArch64 code.

The reader crashed once on the shipped game library -- `TypeError: 'int'
object is not subscriptable` -- and no unit test caught it because the failing
path only runs when a specific mapping is non-empty, which every hand-written
case happened to leave empty.

So this does not test cases someone thought of. It takes the fixture's .text,
starts a 90-instruction window at every single instruction boundary in it, and
asserts the analysis never raises. Any crash is printed with the offset that
produced it, so a failure here is directly reproducible.

Exit 0 if every window survives, 1 otherwise.
"""
from __future__ import annotations

import importlib.util
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "verify_handle_drop.py"
FIXTURE = ROOT / "tests" / "fixtures" / "fake_manager.so"


def load_module():
    spec = importlib.util.spec_from_file_location("verify_handle_drop", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def text_section(data: bytes) -> tuple[int, int]:
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shentsize = struct.unpack_from("<H", data, 0x3A)[0]
    shnum = struct.unpack_from("<H", data, 0x3C)[0]
    shstrndx = struct.unpack_from("<H", data, 0x3E)[0]

    def header(index: int):
        return struct.unpack_from("<IIQQQQIIQQ", data, shoff + index * shentsize)

    strtab = header(shstrndx)[4]
    for index in range(shnum):
        section = header(index)
        name = data[strtab + section[0]:].split(b"\0")[0]
        if name == b".text":
            return section[4], section[5]
    raise SystemExit("no .text section in the fixture")


def main() -> int:
    if not FIXTURE.is_file():
        print(f"{FIXTURE} is missing; rebuild it (see scripts/verify_handle_drop.py --selftest)",
              file=sys.stderr)
        return 2

    module = load_module()
    data = FIXTURE.read_bytes()
    offset, size = text_section(data)

    crashes: dict[tuple[str, str], list[int]] = {}
    checked = 0
    for start in range(offset, offset + size - 16, 4):
        checked += 1
        try:
            module.analyse_argument_shape(data[start:start + 4 * 90])
        except Exception as error:  # noqa: BLE001 - any raise is the failure
            crashes.setdefault((type(error).__name__, str(error)[:70]), []).append(start)

    print(f"windows checked: {checked} ({size} bytes of .text)")
    if not crashes:
        print("no crashes")
        return 0

    for (kind, message), starts in crashes.items():
        shown = ", ".join(f"{s:#x}" for s in starts[:5])
        print(f"FAIL {kind}: {message}  -- at {shown}"
              + (f" (+{len(starts) - 5} more)" if len(starts) > 5 else ""))
    return 1


if __name__ == "__main__":
    sys.exit(main())
