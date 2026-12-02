#!/usr/bin/env python3
"""Reproduce static Trade Cycling observations against the supplied ARM64 build.

Read-only research helper; this does not test or enable gameplay. The exact
library hash is intentional: addresses and conclusions are build-specific.
Requires `python -m pip install capstone`. The library is not redistributed.
"""

import argparse
import hashlib
import struct
import sys
from pathlib import Path

EXPECTED_SHA256 = "3c24bf3a20471be41449f1e5cd9354c657995468e412d1631d9828b3f3824892"
# Literal observations for the exact hashed binary; no ABI or runtime guarantee.
SAVE_KEYS = {
    0x24497FE: b"Riches",
    0x265A103: b"Offers",
    0x2502349: b"ConvertedFromVillagerV1",
    0x2602343: b"TradeTablePath",
    0x2681F81: b"PreferredProfession",
}
# Addresses are ELF virtual addresses; ranges end at instruction boundaries.
RANGES = {
    "server-open": (0xF4A6870, 0xF4A6950),
    "client-update": (0xA2F07B4, 0xA2F0874),
    "client-open-gate": (0xAF61CFC, 0xAF61D94),
    "player-container-gate": (0x101FBAB8, 0x101FBB20),
    "manager-constructor": (0x10166EB0, 0x10166F30),
    "manager-get-slot": (0x10168004, 0x10168224),
    "trade2-screen-initial-counts": (0xA6516DC, 0xA651718),
    "trade2-controller-counts-wrapper": (0x10153A7C, 0x10153B54),
    "trade2-model-counts": (0x10153B54, 0x10153D3C),
    "trade2-screen-tick": (0xA653840, 0xA653870),
    "base-screen-tick-tail": (0x9DD1158, 0x9DD1168),
    "component-definition-copy": (0xC4A8AD8, 0xC4A8C6C),
    "component-explicit-definition-copy": (0xC4A8C6C, 0xC4A8CD0),
    "trade-table-lookup": (0xC4A8D3C, 0xC4A8E84),
    "actor-init-and-load": (0xFD8B79C, 0xFD8B7BC),
    "trade-component-save": (0xC4A91F0, 0xC4A93C4),
    "trade-component-load": (0xC4A97B0, 0xC4A98B4),
    "profession-lock-candidate": (0xC4A7FE8, 0xC4A81EC),
    "profession-query-candidate": (0xC4A7F90, 0xC4A7FE8),
    "profession-set-candidate": (0xC4A81F4, 0xC4A8270),
    "legacy-tier-getter-candidate": (0xC3DD0C0, 0xC3DD0D0),
    "trade-notify-candidate": (0xC4A9F4C, 0xC4AA4FC),
    "recipe-field-accessors": (0x103A7768, 0x103A77B0),
    "trade-xp-setter-candidate": (0xC4AA4FC, 0xC4AA5C4),
    "generate-offers": (0xC4AB3AC, 0xC4AB58C),
    "generation-tier-loop-entry": (0xC4AB58C, 0xC4AB5E8),
    "trade-tier-setter-candidate": (0xC4AA5C4, 0xC4AA68C),
    "max-trade-tier-setter-candidate": (0xC4A8E84, 0xC4A8F4C),
    "recipe-net-id-helper-candidate": (0x103A8C74, 0x103A8CFC),
    "generate-early-return": (0xC4ACF98, 0xC4ACFF4),
    "packet-builder": (0xC4AD728, 0xC4AD794),
    "trade-tier-and-xp-load": (0xFD8B0BC, 0xFD8B234),
    "offer-accessor": (0xC4AA694, 0xC4AA760),
    "old-offers-helper-entry": (0xC4AA760, 0xC4AA7B8),
    "tier-reconcile-entry": (0xC4AB1EC, 0xC4AB274),
    "trade-effect-caller": (0xC57162C, 0xC5717F4),
    "server-manager-install": (0xF4A7BB0, 0xF4A7C10),
    "trade-manager-validity": (0x10168224, 0x10168390),
}


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_segments(f, executable_only=True):
    """Return file-backed ELF64 PT_LOAD ranges for little-endian AArch64."""
    f.seek(0)
    header = f.read(64)
    if len(header) != 64 or header[:6] != b"\x7fELF\x02\x01":
        raise ValueError("not a little-endian ELF64 file")
    if struct.unpack_from("<H", header, 18)[0] != 183:
        raise ValueError("not an AArch64 ELF")
    phoff = struct.unpack_from("<Q", header, 32)[0]
    phentsize, phnum = struct.unpack_from("<HH", header, 54)
    if phentsize < 56 or phnum > 4096:
        raise ValueError("invalid program header table")
    segments = []
    for n in range(phnum):
        f.seek(phoff + n * phentsize)
        entry = f.read(56)
        if len(entry) != 56:
            raise ValueError("truncated program header")
        ptype, flags, offset, vaddr, _, filesz, _, _ = struct.unpack("<IIQQQQQQ", entry)
        if ptype == 1 and (not executable_only or flags & 1):
            segments.append((vaddr, vaddr + filesz, offset))
    if not segments:
        raise ValueError("no matching load segment")
    return segments


def executable_segments(f):
    return load_segments(f, executable_only=True)


def read_virtual_bytes(f, segments, start, end):
    if end <= start:
        raise ValueError("invalid virtual address range")
    for lo, hi, offset in segments:
        if lo <= start and end <= hi:
            f.seek(offset + start - lo)
            data = f.read(end - start)
            if len(data) != end - start:
                raise ValueError("truncated load segment")
            return data
    raise ValueError("range is not in a file-backed load segment")


def read_virtual(f, segments, start, end):
    if end <= start or start % 4 or end % 4:
        raise ValueError("invalid ARM64 instruction range")
    return read_virtual_bytes(f, segments, start, end)


def verify_save_keys(f, segments, keys=SAVE_KEYS):
    """Check exact NUL-terminated literals, not their semantic interpretation."""
    for address, expected in keys.items():
        observed = read_virtual_bytes(f, segments, address, address + len(expected) + 1)
        if observed != expected + b"\0":
            raise ValueError(f"unexpected save-key bytes at {address:#x}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path, help="path to the user's libminecraftpe.so")
    parser.add_argument("--range", choices=RANGES, action="append", dest="ranges",
                        help="limit output to one or more named ranges (default: all)")
    parser.add_argument("--verify-save-keys", action="store_true",
                        help="also verify saved-field NUL-terminated literals via ELF load segments")
    args = parser.parse_args()
    digest = sha256_file(args.library)
    if digest != EXPECTED_SHA256:
        parser.error(f"unsupported library SHA-256: {digest}; refusing build-specific addresses")
    try:
        from capstone import CS_ARCH_ARM64, CS_MODE_ARM, Cs
    except ImportError:
        parser.error("Capstone is required: python -m pip install capstone")
    with args.library.open("rb") as f:
        segments = executable_segments(f)
        if args.verify_save_keys:
            verify_save_keys(f, load_segments(f, executable_only=False))
            for address, key in SAVE_KEYS.items():
                print(f"data literal {address:#x}: {key.decode('ascii')}")
        disassembler = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
        for name in args.ranges or RANGES:
            start, end = RANGES[name]
            data = read_virtual(f, segments, start, end)
            print(f"\n{name}: {start:#x}..{end:#x} (library-relative virtual addresses)")
            decoded = list(disassembler.disasm(data, start))
            if sum(insn.size for insn in decoded) != len(data):
                raise ValueError(f"could not decode the whole {name} range")
            for insn in decoded:
                print(f"{insn.address:09x}: {insn.mnemonic:8} {insn.op_str}")
    print("\nStatic evidence only: no runtime identity, ABI, or synchronization guarantee.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        sys.exit(1)
