#!/usr/bin/env python3
"""Check the BedrockToolsPlus byte signatures against a libminecraftpe.so.

The mod resolves every native function at runtime with a byte pattern
(``src/core/memory/Signatures.cpp``). This script answers, for one concrete
library build, the three questions the game would answer at launch:

* does the pattern still exist at all?
* is it unique, or would the resolver pick one of several matches?
* where does it land (file offset and, for the text segment, virtual address)?

It is strictly read-only: the library is opened, hashed and scanned, never
written. Run it locally or in Colab; it only needs the Python standard library.

    python3 scripts/verify_signatures.py /path/to/libminecraftpe.so
    python3 scripts/verify_signatures.py libminecraftpe.so --json report.json
    python3 scripts/verify_signatures.py libminecraftpe.so --all-sections

Exit status is 0 when every non-empty pattern matches exactly once, 1 otherwise
(missing or ambiguous patterns), and 2 for usage or input errors.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

DEFAULT_SOURCE = Path(__file__).resolve().parents[1] / "src" / "core" / "memory" / "Signatures.cpp"

# The optional vtable slot may be a literal or a named offset constant, so it is
# captured as free text up to the closing brace.
DEFINITION_RE = re.compile(
    r"SignatureDefinition\{\s*SignatureId::(?P<id>\w+)\s*,\s*\"(?P<pattern>[^\"]*)\""
    r"(?:\s*,\s*\"(?P<rtti>[^\"]*)\"(?:\s*,\s*(?P<slot>[^{}]+?))?)?\s*\}"
)

SHF_EXECINSTR = 0x4


class Signature:
    __slots__ = ("id", "pattern", "rtti", "slot", "tokens")

    def __init__(self, signature_id: str, pattern: str, rtti: str, slot: str | None) -> None:
        self.id = signature_id
        self.pattern = pattern
        self.rtti = rtti
        self.slot = slot
        self.tokens = pattern.split()

    @property
    def is_pattern(self) -> bool:
        return bool(self.tokens)


def parse_signatures(source: Path) -> list[Signature]:
    text = source.read_text(encoding="utf-8", errors="replace")
    signatures = [
        Signature(match.group("id"), match.group("pattern"), match.group("rtti") or "", match.group("slot"))
        for match in DEFINITION_RE.finditer(text)
    ]
    if not signatures:
        raise SystemExit(f"no SignatureDefinition entries found in {source}")
    return signatures


# ---------------------------------------------------------------------------
# Minimal ELF64 little-endian reader (only what the report needs).
# ---------------------------------------------------------------------------

class Section:
    __slots__ = ("name", "type", "flags", "addr", "offset", "size")

    def __init__(self, name: str, type_: int, flags: int, addr: int, offset: int, size: int) -> None:
        self.name = name
        self.type = type_
        self.flags = flags
        self.addr = addr
        self.offset = offset
        self.size = size

    @property
    def executable(self) -> bool:
        return bool(self.flags & SHF_EXECINSTR)


def read_sections(data: bytes) -> list[Section]:
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError("not a little-endian ELF64 file")
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)
    if shoff == 0 or shnum == 0 or shentsize < 64:
        raise ValueError("ELF file has no section header table")
    raw = []
    for index in range(shnum):
        base = shoff + index * shentsize
        name, type_, flags, addr, offset, size = struct.unpack_from("<IIQQQQ", data, base)
        raw.append((name, type_, flags, addr, offset, size))
    strtab_base = shoff + shstrndx * shentsize
    strtab_offset, strtab_size = struct.unpack_from("<QQ", data, strtab_base + 0x18)
    names = data[strtab_offset:strtab_offset + strtab_size]

    def name_at(offset: int) -> str:
        end = names.find(b"\0", offset)
        return names[offset:end].decode("utf-8", "replace") if end != -1 else ""

    return [Section(name_at(entry[0]), *entry[1:]) for entry in raw]


def read_build_id(data: bytes, sections: list[Section]) -> str:
    for section in sections:
        if section.name != ".note.gnu.build-id":
            continue
        blob = data[section.offset:section.offset + section.size]
        cursor = 0
        while cursor + 12 <= len(blob):
            namesz, descsz, type_ = struct.unpack_from("<III", blob, cursor)
            cursor += 12
            name = blob[cursor:cursor + namesz]
            cursor += (namesz + 3) & ~3
            desc = blob[cursor:cursor + descsz]
            cursor += (descsz + 3) & ~3
            if type_ == 3 and name.startswith(b"GNU"):
                return desc.hex()
    return ""


# ---------------------------------------------------------------------------
# Pattern matching
# ---------------------------------------------------------------------------

def longest_literal_run(tokens: list[str]) -> tuple[int, int]:
    """Return (start, length) of the longest run of non-wildcard tokens."""
    best_start, best_length = 0, 0
    start = None
    for index, token in enumerate(tokens + ["?"]):
        if token != "?":
            if start is None:
                start = index
        elif start is not None:
            if index - start > best_length:
                best_start, best_length = start, index - start
            start = None
    return best_start, best_length


def matches_at(data: bytes, base: int, tokens: list[str]) -> bool:
    if base < 0 or base + len(tokens) > len(data):
        return False
    window = data[base:base + len(tokens)]
    for token, actual in zip(tokens, window):
        if token != "?" and int(token, 16) != actual:
            return False
    return True


def find_matches(data: bytes, tokens: list[str], limit: int) -> list[int]:
    """All offsets where the pattern matches; stops after ``limit`` hits."""
    if not tokens:
        return []
    start, length = longest_literal_run(tokens)
    if length == 0:
        # Nothing to anchor on; walk every offset (only for all-wildcard patterns).
        return [base for base in range(0, len(data) - len(tokens) + 1) if matches_at(data, base, tokens)][:limit]
    literal = bytes(int(token, 16) for token in tokens[start:start + length])
    results: list[int] = []
    position = data.find(literal)
    while position != -1:
        base = position - start
        if matches_at(data, base, tokens):
            results.append(base)
            if len(results) >= limit:
                break
        position = data.find(literal, position + 1)
    return results


# ---------------------------------------------------------------------------
# Report
# ---------------------------------------------------------------------------

def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 22), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("library", type=Path, help="path to libminecraftpe.so")
    parser.add_argument("--source", type=Path, default=DEFAULT_SOURCE,
                        help="Signatures.cpp to read the patterns from (default: %(default)s)")
    parser.add_argument("--all-sections", action="store_true",
                        help="scan the whole file instead of executable sections only")
    parser.add_argument("--raw", action="store_true",
                        help="treat the input as plain bytes (no ELF parsing)")
    parser.add_argument("--max-matches", type=int, default=8,
                        help="stop counting a pattern after this many matches (default: %(default)s)")
    parser.add_argument("--json", type=Path, default=None, help="also write the report as JSON")
    arguments = parser.parse_args()

    if not arguments.library.is_file():
        print(f"error: {arguments.library} is not a file", file=sys.stderr)
        return 2
    if not arguments.source.is_file():
        print(f"error: {arguments.source} is not a file", file=sys.stderr)
        return 2

    data = arguments.library.read_bytes()
    signatures = parse_signatures(arguments.source)

    sections: list[Section] = []
    build_id = ""
    if not arguments.raw:
        try:
            sections = read_sections(data)
            build_id = read_build_id(data, sections)
        except (ValueError, struct.error, IndexError) as error:
            print(f"error: {error}; pass --raw to scan the file as plain bytes", file=sys.stderr)
            return 2

    if arguments.raw or arguments.all_sections:
        regions = [(0, len(data), "file")]
    else:
        regions = [(s.offset, s.size, s.name) for s in sections if s.executable and s.size]
        if not regions:
            print("error: no executable sections found; pass --all-sections", file=sys.stderr)
            return 2

    def section_for(offset: int) -> Section | None:
        for section in sections:
            if section.offset <= offset < section.offset + section.size:
                return section
        return None

    report: list[dict] = []
    counts = {"ok": 0, "ambiguous": 0, "missing": 0, "vtable": 0, "empty": 0}
    for signature in signatures:
        if not signature.is_pattern:
            kind = "vtable" if signature.rtti else "empty"
            counts[kind] += 1
            report.append({"id": signature.id, "status": kind, "rtti": signature.rtti,
                           "vtable_slot": signature.slot, "matches": []})
            continue
        hits: list[int] = []
        for offset, size, _name in regions:
            # find_matches returns offsets relative to the slice; make them file offsets.
            hits.extend(offset + hit for hit in find_matches(data[offset:offset + size], signature.tokens,
                                                             arguments.max_matches))
            if len(hits) >= arguments.max_matches:
                break
        hits = sorted(set(hits))
        if len(hits) == 1:
            status = "ok"
        elif not hits:
            status = "missing"
        else:
            status = "ambiguous"
        counts[status] += 1
        entries = []
        for hit in hits:
            section = section_for(hit)
            entries.append({
                "file_offset": hit,
                "vaddr": section.addr + (hit - section.offset) if section else None,
                "section": section.name if section else None,
            })
        report.append({"id": signature.id, "status": status, "pattern": signature.pattern,
                       "match_count": len(hits), "matches": entries})

    print(f"library   : {arguments.library}")
    print(f"size      : {len(data)} bytes")
    print(f"sha256    : {sha256_file(arguments.library)}")
    if build_id:
        print(f"build id  : {build_id}")
    if regions and not (arguments.raw or arguments.all_sections):
        print("scanned   : " + ", ".join(f"{name} (+0x{offset:x}, {size} bytes)" for offset, size, name in regions))
    print(f"signatures: {len(signatures)} from {arguments.source}")
    print()
    print(f"{'status':<10} {'id':<52} matches")
    for entry in report:
        if entry["status"] in ("vtable", "empty"):
            detail = entry.get("rtti") or "(no pattern)"
            print(f"{entry['status']:<10} {entry['id']:<52} {detail}")
            continue
        shown = ", ".join(
            f"0x{match['vaddr']:x}" if match["vaddr"] is not None else f"+0x{match['file_offset']:x}"
            for match in entry["matches"][:4]
        )
        if entry["match_count"] > 4:
            shown += ", ..."
        print(f"{entry['status']:<10} {entry['id']:<52} {entry['match_count']}  {shown}")
    print()
    print(f"ok={counts['ok']} ambiguous={counts['ambiguous']} missing={counts['missing']} "
          f"vtable={counts['vtable']} empty={counts['empty']}")

    if arguments.json:
        payload = {
            "library": str(arguments.library),
            "size": len(data),
            "sha256": sha256_file(arguments.library),
            "build_id": build_id,
            "counts": counts,
            "signatures": report,
        }
        arguments.json.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        print(f"json report written to {arguments.json}")

    return 0 if counts["ambiguous"] == 0 and counts["missing"] == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
