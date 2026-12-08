#!/usr/bin/env python3
"""Feed every instruction boundary in the fixture to the verifier helpers.

The verifier no longer carries the old prologue interpreter, but its branch and
wrapper checks still must never raise on arbitrary AArch64 words. When the
cross-compiled fixture is present this walks every 90-word window in its .text;
otherwise it exercises the same helpers on the built-in real-library words.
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
    module = load_module()
    if FIXTURE.is_file():
        data = FIXTURE.read_bytes()
        offset, size = text_section(data)
        size -= size % 4
        starts = range(offset, offset + size - 16, 4)
        source = f"{size} bytes of fixture .text"
    else:
        words = (
            list(module.DROP_WRAPPER_WORDS)
            + [0] * 7
            + list(module.DROP_DECODER_WORDS)
            + [0] * 16
        )
        data = struct.pack(f"<{len(words)}I", *words)
        offset, size = 0, len(data)
        starts = range(0, len(data) - 16, 4)
        source = "built-in real-library words (fixture absent)"

    crashes: dict[tuple[str, str], list[int]] = {}
    checked = 0
    for start in starts:
        checked += 1
        window = data[start:start + 4 * 90]
        try:
            words = list(struct.unpack(f"<{len(window) // 4}I", window))
            module.branch_target(words, 0x1000)
            for index in range(len(words)):
                module.call_target(words, 0x1000, index)
            module.analyse_drop_words(words, words[3:])
        except Exception as error:  # noqa: BLE001 - any raise is the failure
            crashes.setdefault((type(error).__name__, str(error)[:70]), []).append(start)

    print(f"windows checked: {checked} ({source})")
    if not crashes:
        print("no crashes")
        return 0

    for (kind, message), offsets in crashes.items():
        shown = ", ".join(f"{offset:#x}" for offset in offsets[:5])
        print(f"FAIL {kind}: {message} -- at {shown}"
              + (f" (+{len(offsets) - 5} more)" if len(offsets) > 5 else ""))
    return 1


if __name__ == "__main__":
    sys.exit(main())
