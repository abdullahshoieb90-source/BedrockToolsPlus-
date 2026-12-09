#!/usr/bin/env python3
"""Verify the Aim Assist signatures against a real libminecraftpe.so.

Read-only. Aim Assist needs exactly eleven native entry points to be
findable in the running build:

    NormalTick, ClientInstanceUpdate, ClientInstanceGetLocalPlayer,
    GameModeUseItemAsAttack, SurvivalModeUseItemAsAttack,
    GameModeAttackInternal, BlockSourceIsSolidBlockingBlock,
    LocalPlayerApplyTurnDelta, ActorIsPlayer, ActorIsInvisible,
    ActorFetchNearbyActorsSorted

The byte patterns below are copied from src/core/memory/Signatures.cpp
(the repository table, synchronized with the 1.26.70.X compatibility update).
Pass --signatures-cpp <path> to re-read them from the repository instead
of the embedded copy; the report says
which source was used, and tests/test_aimassist_colab.py fails if the
embedded copy drifts from the C++ table.

Usage:
    python3 scripts/verify_aimassist_signatures.py /path/to/libminecraftpe.so --verbose
    python3 scripts/verify_aimassist_signatures.py /path/to/libminecraftpe.so --json report.json
    python3 scripts/verify_aimassist_signatures.py --selftest

Exit codes: 0 = every signature found (CONSISTENT), 1 = at least one
signature missing (MISSING), 2 = input/usage error.

Verdicts:
    CONSISTENT  every pattern matched at least once. A pattern with more
                than one hit is flagged `non_unique` in the report. The
                runtime scanner rejects ambiguous duplicates (fails closed),
                so a second hit needs review even though it is not a script error.
    MISSING     at least one pattern matched nowhere. On that build the
                mod's resolver returns 0 for the missing entry point and
                Aim Assist stays inert instead of calling through a
                wrong address -- that fail-closed behaviour is intended.
"""

import argparse
import hashlib
import json
import mmap
import re
import struct
import sys
from collections import Counter
from pathlib import Path

SCRIPT_VERSION = "2"

# Embedded copy of the patterns from src/core/memory/Signatures.cpp.
PATTERNS = {
    "NormalTick": "? ? ? FC ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 ? ? ? D1 54 D0 3B D5 F3 03 00 AA ? ? ? F9 ? ? ? F8 ? ? ? 39",
    "ClientInstanceUpdate": "? ? ? FC ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 ? ? ? D1 59 D0 3B D5 ? ? ? 52 F5 03 02 2A",
    "ClientInstanceGetLocalPlayer": "? ? ? D1 ? ? ? A9 ? ? ? F9 ? ? ? 91 53 D0 3B D5 E8 03 00 AA ? ? ? 91 ? ? ? F9 ? ? ? 91 ? ? ? F8 ? ? ? ? ? ? ? 91 ? ? ? ? ? ? ? 36 ? ? ? 91 ? ? ? 52 ? ? ? ? ? ? ? ? E0 03 1F AA ? ? ? F9 ? ? ? F8 1F 01 09 EB ? ? ? 54 ? ? ? A9 ? ? ? F9 ? ? ? 91 C0 03 5F D6 ? ? ? ? C0 03 5F D6 C0 03 5F D6 ? ? ? A9 ? ? ? F9",
    "GameModeUseItemAsAttack": "? ? ? D1 ? ? ? A9 ? ? ? F9 ? ? ? A9 ? ? ? A9 ? ? ? 91 57 D0 3B D5 F6 03 00 AA ? ? ? 91 ? ? ? F9 F4 03 03 2A F5 03 02 AA",
    "SurvivalModeUseItemAsAttack": "? ? ? 39 ? ? ? 34 ? ? ? ? ? ? ? 39 ? ? ? 34 E0 03 1F 2A C0 03 5F D6 ? ? ? ? ? ? ? 39 ? ? ? 34 ? ? ? ? ? ? ? 39 ? ? ? 34 ? ? ? A9 FD 03 00 91 E1 03 1F 2A ? ? ? ? E0 03 1F 2A ? ? ? A8 C0 03 5F D6 ? ? ? 12 ? ? ? ?",
    "GameModeAttackInternal": "? ? ? D1 ? ? ? A9 ? ? ? F9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 58 D0 3B D5 F3 03 00 AA F4 03 03 AA ? ? ? F9 F5 03 02 2A",
    "BlockSourceIsSolidBlockingBlock": "? ? ? F9 ? ? ? B9 ? ? ? 29 ? ? ? F9 E1 03 08 2A 80 00 1F D6 ? ? ? D1 ? ? ? A9",
    "LocalPlayerApplyTurnDelta": "? ? ? D1 ? ? ? 6D ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 56 D0 3B D5 F3 03 00 AA F4 03 01 AA",
    "ActorIsPlayer": "? ? ? F9 ? ? ? 52 ? ? ? 72 ? ? ? A9 08 01 0B CB ? ? ? D3 ? ? ? 51 0C 01 0A 8A ? ? ? B9 6B 0D 0C 8B ? ? ? F9 ? ? ? F9 ? ? ? B1 ? ? ? 54 8B 15 0B 8B ? ? ? B9 BF 01 0A 6B ? ? ? 54 ? ? ? F9 7F 01 09 EB ? ? ? 54 ? ? ? F9 ? ? ? B4 ? ? ? A9 ? ? ? D3 6B 01 09 CB 5F 0D 8B EB ? ? ? 54 ? ? ? F8 ? ? ? B4 ? ? ? 92 ? ? ? 12 ? ? ? 92 ? ? ? B8 28 01 08 4A ? ? ? 12 1F 01 09 6B E0 27 9F 1A C0 03 5F D6 E0 03 1F 2A C0 03 5F D6 ? ? ? D1 ? ? ? FD ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 56 D0 3B D5",
    "ActorIsInvisible": "? ? ? 91 ? ? ? 52 ? ? ? ? ? ? ? D1 ? ? ? A9 ? ? ? A9 ? ? ? 91 54 D0 3B D5 ? ? ? F9 ? ? ? F8 ? ? ? 39 ? ? ? F9",
    "ActorFetchNearbyActorsSorted": "? ? ? D1 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 5B D0 3B D5 F3 03 08 AA F5 03 02 2A ? ? ? F9",
}

REQUIRED = list(PATTERNS.keys())
MAX_HITS_REPORTED = 8


def parse_pattern(text):
    """'FC ? ? ? A9' -> [0xFC, None, None, None, 0xA9]."""
    out = []
    for tok in text.split():
        out.append(None if tok == "?" else int(tok, 16))
    return out


def extract_patterns_from_cpp(cpp_path):
    """Re-read the needed patterns from Signatures.cpp."""
    text = Path(cpp_path).read_text(errors="replace")
    found = {}
    for name in REQUIRED:
        m = re.search(r"SignatureId::" + re.escape(name) + r',\s*"([^"]*)"', text)
        if m:
            found[name] = m.group(1)
    return found


def longest_literal_run(pattern):
    """(offset, bytes) of the longest run of non-wildcard bytes."""
    best_off, best = 0, b""
    cur_off, cur = None, bytearray()
    for i, b in enumerate(pattern):
        if b is None:
            if len(cur) > len(best):
                best_off, best = cur_off, bytes(cur)
            cur_off, cur = None, bytearray()
        else:
            if cur_off is None:
                cur_off = i
            cur.append(b)
    if len(cur) > len(best):
        best_off, best = cur_off, bytes(cur)
    return best_off, best


def scan_pattern(data, pattern, max_hits=MAX_HITS_REPORTED):
    """All offsets where `pattern` matches in `data` (bytes-like).

    Anchors on the longest literal run so a 342 MB library scans in
    seconds instead of a naive wildcard sweep. Returns (offsets, total)
    where offsets is capped at max_hits but total counts every hit.
    """
    if not pattern:
        return [], 0
    anchor_off, anchor = longest_literal_run(pattern)
    if len(anchor) < 4:
        # No usable anchor: fall back to a direct sweep (tiny inputs only,
        # e.g. the selftest).
        hits = []
        n = len(pattern)
        for i in range(0, max(0, len(data) - n + 1)):
            if all(p is None or data[i + j] == p for j, p in enumerate(pattern)):
                hits.append(i)
                if len(hits) >= max_hits:
                    break
        return hits, len(hits)
    hits = []
    total = 0
    start = 0
    while True:
        idx = data.find(anchor, start)
        if idx < 0:
            break
        cand = idx - anchor_off
        if cand >= 0 and cand + len(pattern) <= len(data):
            if all(p is None or data[cand + j] == p for j, p in enumerate(pattern)):
                total += 1
                if len(hits) < max_hits:
                    hits.append(cand)
        start = idx + 1
    return hits, total


def parse_load_segments(data):
    """PT_LOAD (offset, vaddr, filesz) list from an ELF64 header, or []."""
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return []
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize = struct.unpack_from("<H", data, 54)[0]
    e_phnum = struct.unpack_from("<H", data, 56)[0]
    segs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        if off + 56 > len(data):
            break
        p_type, _flags, p_offset, p_vaddr, _paddr, p_filesz = struct.unpack_from(
            "<IIQQQQ", data, off)
        if p_type == 1:  # PT_LOAD
            segs.append((p_offset, p_vaddr, p_filesz))
    return segs


def file_offset_to_va(offset, segments):
    for p_offset, p_vaddr, p_filesz in segments:
        if p_offset <= offset < p_offset + p_filesz:
            return p_vaddr + (offset - p_offset)
    return None


def find_version_strings(data, limit_hits=200):
    """Most common dotted version strings ('1.26.66.2' style) in the file."""
    counts = Counter()
    start = 0
    needle = b"1.26."
    while len(counts) < 100000:
        idx = data.find(needle, start)
        if idx < 0:
            break
        end = idx
        while end < len(data) and (48 <= data[end] <= 57 or data[end] == 46):
            end += 1
        try:
            text = bytes(data[idx:end]).decode("ascii")
        except Exception:
            text = ""
        if text and text.count(".") >= 2:
            counts[text] += 1
        start = idx + 1
        if sum(counts.values()) >= limit_hits and len(counts) > 3:
            # Enough samples to name the build; keep scanning cheap on
            # huge files but do not stop at the first hit.
            if sum(counts.values()) >= limit_hits * 4:
                break
    return counts.most_common(5)


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def build_report(library, patterns, verbose=False):
    library = Path(library)
    size = library.stat().st_size
    report = {
        "tool": "verify_aimassist_signatures.py",
        "tool_version": SCRIPT_VERSION,
        "library": str(library),
        "size": size,
        "sha256": sha256_of(library),
        "signatures": {},
        "verdict": "MISSING",
        "missing": [],
    }
    with open(library, "rb") as f:
        data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        try:
            is_elf64 = data[:4] == b"\x7fELF" and data[4] == 2
            machine = struct.unpack_from("<H", data, 18)[0] if len(data) >= 20 else None
            segments = parse_load_segments(data) if is_elf64 else []
            report["elf"] = {
                "is_elf64_le": bool(is_elf64),
                "machine": machine,  # 183 == AArch64
                "load_segments": len(segments),
            }
            report["version_strings"] = [
                {"version": v, "hits": c} for v, c in find_version_strings(data)
            ]
            for name in REQUIRED:
                pattern = parse_pattern(patterns[name])
                offsets, total = scan_pattern(data, pattern)
                entry = {
                    "status": "FOUND" if total > 0 else "MISSING",
                    "count": total,
                    "non_unique": total > 1,
                    "pattern_tokens": len(pattern),
                    "hits": [
                        {
                            "file_offset": hex(o),
                            "va": (hex(va) if (va := file_offset_to_va(o, segments)) is not None else None),
                        }
                        for o in offsets
                    ],
                }
                report["signatures"][name] = entry
                if total == 0:
                    report["missing"].append(name)
                if verbose:
                    print(f"  {name:<34} {entry['status']:<7} count={total}"
                          + ("  (ambiguous: runtime scanner rejects duplicates)" if total > 1 else ""))
        finally:
            data.close()
    if not report["missing"]:
        report["verdict"] = "CONSISTENT"
    return report


def selftest():
    """Synthetic checks: planted pattern found, absent pattern rejected,
    VA mapping through a fake PT_LOAD layout."""
    def plant(pattern_text, fill=0xAA):
        return bytes((fill if tok is None else tok) for tok in parse_pattern(pattern_text))

    buf = bytearray(b"\x00" * 4096)
    needle = plant(PATTERNS["LocalPlayerApplyTurnDelta"])
    buf[1024:1024 + len(needle)] = needle
    needle2 = plant(PATTERNS["ActorIsPlayer"], fill=0x5A)
    buf[3000:3000 + len(needle2)] = needle2

    hits, total = scan_pattern(bytes(buf), parse_pattern(PATTERNS["LocalPlayerApplyTurnDelta"]))
    assert total == 1 and hits == [1024], (hits, total)
    hits, total = scan_pattern(bytes(buf), parse_pattern(PATTERNS["ActorIsPlayer"]))
    assert total == 1 and hits == [3000], (hits, total)
    hits, total = scan_pattern(bytes(buf), parse_pattern(PATTERNS["ActorFetchNearbyActorsSorted"]))
    assert total == 0, (hits, total)

    segs = [(0x0, 0x100000, 0x800), (0x800, 0x200000, 0x800)]
    assert file_offset_to_va(0x10, segs) == 0x100010
    assert file_offset_to_va(0x810, segs) == 0x200010
    assert file_offset_to_va(0x9000, segs) is None
    print("selftest passed")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("library", nargs="?", help="path to libminecraftpe.so")
    ap.add_argument("--json", dest="json_out", default=None, help="write the report as JSON here")
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--signatures-cpp", default=None,
                    help="re-read patterns from Signatures.cpp instead of the embedded copy")
    ap.add_argument("--selftest", action="store_true", help="run synthetic checks and exit")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()
    if not args.library:
        ap.error("library path required (or --selftest)")

    patterns = dict(PATTERNS)
    source = "embedded (copied from Signatures.cpp)"
    if args.signatures_cpp:
        extracted = extract_patterns_from_cpp(args.signatures_cpp)
        missing = [n for n in REQUIRED if n not in extracted]
        if missing:
            print(f"error: Signatures.cpp lacks patterns for: {', '.join(missing)}", file=sys.stderr)
            return 2
        drift = [n for n in REQUIRED if extracted[n] != PATTERNS[n]]
        if drift:
            print(f"warning: embedded patterns drift from Signatures.cpp for: {', '.join(drift)}",
                  file=sys.stderr)
        patterns = extracted
        source = f"Signatures.cpp ({args.signatures_cpp})"

    library = Path(args.library)
    if not library.is_file() or library.stat().st_size < 1_000_000:
        print(f"error: not a plausible libminecraftpe.so: {library}", file=sys.stderr)
        return 2

    print(f"library: {library} ({library.stat().st_size} bytes)")
    print(f"patterns: {source}")
    report = build_report(library, patterns, verbose=args.verbose)
    report["pattern_source"] = source
    if report["elf"]["machine"] not in (None, 183):
        print(f"warning: ELF machine is {report['elf']['machine']}, expected 183 (AArch64)",
              file=sys.stderr)
    versions = ", ".join(f"{v['version']} x{v['hits']}" for v in report["version_strings"]) or "(none found)"
    print(f"version strings: {versions}")
    print(f"verdict: {report['verdict']}"
          + (f" (missing: {', '.join(report['missing'])})" if report["missing"] else
             " (every Aim Assist signature matched at least once)"))
    if args.json_out:
        Path(args.json_out).write_text(json.dumps(report, indent=2, ensure_ascii=False))
        print(f"report written: {args.json_out}")
    return 0 if report["verdict"] == "CONSISTENT" else 1


if __name__ == "__main__":
    raise SystemExit(main())
