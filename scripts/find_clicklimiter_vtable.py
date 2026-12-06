#!/usr/bin/env python3
"""Read the GameMode vtable slots Click Limiter needs out of one libminecraftpe.so.

Click Limiter paces every discrete click through hooks the mod already has. The
one thing those hooks cannot see is ``continueDestroyBlock``: the game calls it
itself, once per tick, while a break target is held down. Reaching it needs a
vtable slot, and a wrong slot is not a wrong value - it is a jump into whatever
sits there, which takes the game down (see include/bedrocktools/sdk/GameBuild.hpp).

So this script does not guess. It CALIBRATES, and it does not depend on RTTI:

  1. It resolves the byte patterns the mod already ships for the neighbouring
     GameMode interaction functions (startDestroyBlock, stopDestroyBlock,
     startBuildBlock, useItem, useItemAsAttack, useItemOn, interact, attack).
     Each of those is an ADDRESS the mod can already reach at runtime.
  2. A vtable is only a table of pointers, so it searches the pointer sections
     for a slot holding useItem's address. The C++ commits to useItem being slot
     12, which fixes where the table starts: address_point = slot - 12 * 8.
  3. It then verifies that candidate against a SECOND, independent commitment -
     attack at slot 16 (attackKindFor()) - and labels every other slot whose
     address matches a resolved pattern. A table that satisfies both numbers is
     GameMode's vtable; one that does not is discarded and reported.
  4. Only then does it derive continueDestroyBlock from its position between the
     labelled startDestroyBlock and stopDestroyBlock, corroborated by
     disassembly: unlike destroyBlock, continueDestroyBlock takes a ``bool*``
     out-parameter and so touches x2.
  5. SurvivalMode's vtable is located the same way from its own anchors, and the
     script reports whether the derived slot holds the SAME address as GameMode's
     (inherited, so one hook covers both) or a distinct override needing its own.

Because nothing here reads a typeinfo name, a build with stripped or renamed
RTTI still yields an answer. The RTTI route pl::memory::resolveVtableFunction()
takes is reported separately as corroboration, never as a requirement.

If the anchors do not line up the script says so and prints nothing to paste.
That is the point: an unverified slot must never reach Signatures.cpp.

Strictly read-only: the library is opened, hashed and scanned, never written.
Standard library only; capstone is used when present and skipped when not.

    python3 scripts/find_clicklimiter_vtable.py /path/to/libminecraftpe.so
    python3 scripts/find_clicklimiter_vtable.py libminecraftpe.so --json report.json

In Google Colab, with the library on Drive (or run tools/click_limiter_colab.ipynb,
which does all of this and saves the report back to Drive):

    from google.colab import drive; drive.mount("/content/drive")
    !curl -sO https://raw.githubusercontent.com/abdullahshoieb90-source/BedrockToolsPlus-/main/scripts/verify_signatures.py
    !curl -sO https://raw.githubusercontent.com/abdullahshoieb90-source/BedrockToolsPlus-/main/scripts/find_clicklimiter_vtable.py
    !python3 find_clicklimiter_vtable.py /content/drive/MyDrive/libminecraftpe.so

Exit status is 0 when the anchors verified and a slot was derived, 1 when they
did not (nothing may be pasted), and 2 for usage or input errors.
"""

from __future__ import annotations

import argparse
import bisect
import json
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from verify_signatures import (  # noqa: E402  (same directory, reused on purpose)
    find_matches,
    parse_signatures,
    read_build_id,
    read_sections,
    sha256_file,
)

DEFAULT_SOURCE = Path(__file__).resolve().parents[1] / "src" / "core" / "memory" / "Signatures.cpp"

SHF_ALLOC = 0x2
SHT_RELA = 4
R_AARCH64_RELATIVE = 0x403

# Sections a vtable can live in, most likely first. Anything ALLOC and not
# executable is searched if none of these exist, so an unusual linker script
# still gets a look rather than a silent "not found".
POINTER_SECTION_NAMES = (".data.rel.ro", ".data.rel.ro.local", ".data", ".got")

REFERENCE_TYPE = "8GameMode"
SUBCLASS_TYPE = "12SurvivalMode"

# The two slot numbers the C++ already commits to. Slot 12 LOCATES the table;
# slot 16 then confirms it, so a table that only satisfies one of the two is not
# the layout this SDK was read from and no slot may be trusted.
KNOWN_SLOTS = {
    REFERENCE_TYPE: {12: "GameModeUseItem", 16: "GameModeAttack"},
    SUBCLASS_TYPE: {12: "SurvivalModeUseItem", 16: "SurvivalModeAttack"},
}

# Pattern ids worth resolving, per vtable. Anything else is ignored: resolving
# all ~160 patterns would spend minutes on slots this question does not need.
ANCHOR_IDS = {
    REFERENCE_TYPE: [
        "GameModeStartDestroyBlock",
        "GameModeStopDestroyBlock",
        "GameModeStartBuildBlock",
        "GameModeUseItem",
        "GameModeUseItemAsAttack",
        "GameModeUseItemOn",
        "GameModeInteract",
        "GameModeAttack",
    ],
    SUBCLASS_TYPE: [
        "SurvivalModeStartDestroyBlock",
        "SurvivalModeStartBuildBlock",
        "SurvivalModeUseItem",
        "SurvivalModeUseItemAsAttack",
        "SurvivalModeUseItemOn",
        "SurvivalModeInteract",
        "SurvivalModeAttack",
    ],
}

ALL_ANCHOR_IDS = sorted({name for ids in ANCHOR_IDS.values() for name in ids})

# How many slots to read from a candidate address point. GameMode has well under
# this many virtuals, and read_vtable stops at the first non-code entry anyway.
SLOT_LIMIT = 64


class Library:
    """One ELF image, plus the VA/file-offset arithmetic the scan needs."""

    def __init__(self, data: bytes, path: Path | None = None) -> None:
        self.path = path
        self.data = data
        self.sections = read_sections(data)
        self.build_id = read_build_id(data, self.sections)
        self.executable = [s for s in self.sections if s.executable and s.size]
        if not self.executable:
            raise ValueError("no executable sections; is this really a .so?")
        self.pointer_fixups = self._read_relative_addends()
        # Reverse index, so a .rela.dyn build with millions of addends does not
        # turn every value lookup into a full pass over them.
        self.fixups_by_value: dict = {}
        for va, addend in self.pointer_fixups.items():
            if va % 8 == 0:
                self.fixups_by_value.setdefault(addend, []).append(va)
        self.pointer_sections = self._select_pointer_sections()
        self._blobs: dict = {}
        self._index_sections()

    # -- sections ---------------------------------------------------------

    def _index_sections(self) -> None:
        """Sort the sections by address and by file offset for bisect lookups.

        A 342 MB library resolves tens of thousands of addresses; a linear scan
        of the section table for each one turns a seconds-long scan into an
        hours-long one.
        """
        sized = [s for s in self.sections if s.size]
        self._by_va = sorted(((s.addr, s.addr + s.size, s) for s in sized))
        self._va_keys = [entry[0] for entry in self._by_va]
        self._by_offset = sorted(((s.offset, s.offset + s.size, s) for s in sized))
        self._offset_keys = [entry[0] for entry in self._by_offset]

    def blob(self, section):
        """The section's bytes, copied once and reused."""
        cached = self._blobs.get(section.name)
        if cached is None:
            cached = self._blobs[section.name] = self.data[
                section.offset:section.offset + section.size]
        return cached


    def _select_pointer_sections(self) -> list:
        named = []
        for name in POINTER_SECTION_NAMES:
            for section in self.sections:
                if section.name == name and section.size and section not in named:
                    named.append(section)
        if named:
            return named
        return [s for s in self.sections
                if s.size and not s.executable and (s.flags & SHF_ALLOC)]

    def section(self, name: str):
        for section in self.sections:
            if section.name == name and section.size:
                return section
        return None

    def section_of_offset(self, offset: int):
        index = bisect.bisect_right(self._offset_keys, offset) - 1
        if index < 0:
            return None
        start, end, section = self._by_offset[index]
        return section if start <= offset < end else None

    def va_to_offset(self, va: int):
        index = bisect.bisect_right(self._va_keys, va) - 1
        if index < 0:
            return None
        start, end, section = self._by_va[index]
        return section.offset + (va - start) if start <= va < end else None

    def offset_to_va(self, offset: int):
        section = self.section_of_offset(offset)
        return section.addr + (offset - section.offset) if section else None

    def is_code(self, va: int) -> bool:
        return any(s.addr <= va < s.addr + s.size for s in self.executable)

    # -- pointer tables ---------------------------------------------------

    def _read_relative_addends(self) -> dict:
        """R_AARCH64_RELATIVE addends, keyed by the VA they are applied to.

        Android libraries normally store the addend in place and describe it
        with a compact .relr.dyn, in which case the raw bytes already hold the
        link-time VA. Some builds use .rela.dyn instead, where the slot in the
        image is zero and the addend lives in the relocation record. Reading
        both and preferring the in-place value makes the scan work either way.
        """
        addends = {}
        for section in self.sections:
            if section.type != SHT_RELA or not section.size:
                continue
            blob = self.data[section.offset:section.offset + section.size]
            for base in range(0, len(blob) - 23, 24):
                offset, info, addend = struct.unpack_from("<QQq", blob, base)
                if info & 0xFFFFFFFF == R_AARCH64_RELATIVE:
                    addends[offset] = addend & 0xFFFFFFFFFFFFFFFF
        return addends

    def pointer_at(self, va: int):
        """The effective 64-bit pointer stored at a virtual address.

        Returns None only when the address is not mapped at all. A slot holding
        zero is a REAL zero and comes back as 0: that distinction is what lets
        the offset-to-top == 0 test identify a primary vtable, since every
        primary vtable stores exactly zero there.
        """
        offset = self.va_to_offset(va)
        if offset is None or offset + 8 > len(self.data):
            return None
        in_place = struct.unpack_from("<Q", self.data, offset)[0]
        if in_place:
            return in_place
        # Zero in the image means either a genuine zero or a build that keeps the
        # addend in .rela.dyn; prefer the addend, fall back to the zero itself.
        return self.pointer_fixups.get(va, 0)

    def slots_holding(self, value: int, limit: int = 64) -> list:
        """Virtual addresses of aligned pointer slots whose value is `value`.

        Searches the packed little-endian form with bytes.find (C speed, which
        matters on a 342 MB image) and then, for builds that keep the addend in
        .rela.dyn instead of in place, the relocation records as well.
        """
        found = []
        needle = struct.pack("<Q", value)
        for section in self.pointer_sections:
            blob = self.blob(section)
            position = blob.find(needle)
            while position != -1 and len(found) < limit:
                va = section.addr + position
                if va % 8 == 0:
                    found.append({"va": va, "section": section.name, "via": "in-place"})
                position = blob.find(needle, position + 1)
        for va in self.fixups_by_value.get(value, ()):
            if len(found) >= limit:
                break
            if any(entry["va"] == va for entry in found):
                continue
            offset = self.va_to_offset(va)
            section = self.section_of_offset(offset) if offset is not None else None
            found.append({"va": va, "section": section.name if section else "?",
                          "via": "rela.dyn"})
        return sorted(found, key=lambda entry: entry["va"])

    def find_string(self, name: str, limit: int = 8) -> list:
        """Every NUL-terminated occurrence of `name`, with what precedes it.

        Diagnostic: it shows whether a typeinfo name is stored bare
        ("8GameMode\\0") or with its symbol prefix ("_ZTS8GameMode\\0"), which is
        the difference between an RTTI lookup succeeding and silently missing.
        """
        needle = name.encode("ascii") + b"\0"
        hits = []
        position = self.data.find(needle)
        while position != -1 and len(hits) < limit:
            preceding = self.data[max(0, position - 8):position]
            section = self.section_of_offset(position)
            hits.append({
                "offset": position,
                "va": self.offset_to_va(position),
                "section": section.name if section else "?",
                "preceded_by": preceding.decode("latin-1").replace("\0", "\\0"),
                "nul_before": preceding.endswith(b"\0"),
            })
            position = self.data.find(needle, position + 1)
        return hits


def resolve_anchors(library: Library, source: Path) -> dict:
    """Resolve the shipped byte patterns and return {id: [VA, ...]}."""
    wanted = set(ALL_ANCHOR_IDS)
    resolved = {}
    for signature in parse_signatures(source):
        if not signature.is_pattern or signature.id not in wanted:
            continue
        offsets = find_matches(library.data, signature.tokens, limit=16)
        vas = sorted({va for va in (library.offset_to_va(o) for o in offsets) if va is not None})
        resolved[signature.id] = vas
    return resolved


def unique_addresses(anchors: dict) -> dict:
    """{id: VA} for patterns that matched exactly once.

    Only an unambiguous pattern can anchor or label anything: a pattern that
    matched twice in this build says nothing reliable about either address.
    """
    return {key: values[0] for key, values in anchors.items() if len(values) == 1}


def read_vtable(library: Library, address_point: int, limit: int = SLOT_LIMIT) -> list:
    """Slot values from the address point, stopping at the first non-code entry."""
    slots = []
    for index in range(limit):
        value = library.pointer_at(address_point + index * 8)
        if value is None or not library.is_code(value):
            break
        slots.append(value)
    return slots


def label_slots(slots: list, unique: dict) -> dict:
    """Map slot index -> the signature id whose address sits there."""
    by_address = {va: key for key, va in unique.items()}
    return {index: by_address[value] for index, value in enumerate(slots) if value in by_address}


def locate_vtables(library: Library, unique: dict, known: dict) -> list:
    """Find candidate vtables by anchoring on the slot numbers the C++ fixes.

    For each known (slot, pattern) pair, every pointer slot holding that
    pattern's address implies one address point: slot_va - index * 8. Each
    candidate is then read and checked against ALL the known pairs, so a table
    that only accidentally contains one anchor is rejected.
    """
    candidates = {}
    for index, anchor_id in known.items():
        va = unique.get(anchor_id)
        if va is None:
            continue
        for slot in library.slots_holding(va):
            address_point = slot["va"] - index * 8
            if address_point % 8 or library.va_to_offset(address_point) is None:
                continue
            entry = candidates.get(address_point)
            if entry is None:
                slots = read_vtable(library, address_point)
                entry = candidates[address_point] = {
                    "address_point": address_point,
                    "slots": slots,
                    "labels": label_slots(slots, unique),
                    "found_via": [],
                }
            entry["found_via"].append(
                f"{anchor_id} at slot {index} (pointer slot {hex(slot['va'])} in {slot['section']}, {slot['via']})")

    results = []
    for entry in candidates.values():
        mismatches = []
        for index, anchor_id in known.items():
            actual = entry["labels"].get(index)
            if actual != anchor_id:
                mismatches.append(
                    f"slot {index} holds {actual or 'an unlabelled function'}, expected {anchor_id}")
        entry["mismatches"] = mismatches
        entry["verified"] = not mismatches and len(entry["slots"]) > max(known)
        results.append(entry)
    return sorted(results, key=lambda entry: (not entry["verified"], entry["address_point"]))


def check_rtti(library: Library, type_name: str, unique: dict) -> dict:
    """Corroborate with the RTTI route pl::memory uses. Never a requirement.

    Reports what that route would resolve, so a build whose typeinfo names are
    stripped or stored under a different symbol is visible rather than fatal.
    """
    result = {"type_name": type_name, "name_occurrences": library.find_string(type_name),
              "typeinfo": None, "address_point": None, "note": None}
    table = library.section(".data.rel.ro")
    if table is None:
        result["note"] = "no .data.rel.ro section"
        return result
    if not result["name_occurrences"]:
        result["note"] = "no NUL-terminated occurrence of that name anywhere in the file"
        return result

    for occurrence in result["name_occurrences"]:
        name_va = occurrence["va"]
        if name_va is None:
            continue
        # findTypeInfo(): the __type_info object whose name pointer is name_va,
        # i.e. the slot holding it minus one. slots_holding searches the packed
        # bytes at C speed; walking the section in Python would take hours on a
        # table this size.
        typeinfo = None
        for slot in library.slots_holding(name_va):
            if table.addr <= slot["va"] < table.addr + table.size:
                typeinfo = slot["va"] - 8
                break
        if typeinfo is None:
            continue
        # findPrimaryVtableSlot(): a slot holding that typeinfo, preceded by a
        # zero offset-to-top; the address point is the next slot.
        for slot in library.slots_holding(typeinfo):
            if library.pointer_at(slot["va"] - 8) != 0:
                continue
            address_point = slot["va"] + 8
            result["typeinfo"] = hex(typeinfo)
            result["address_point"] = hex(address_point)
            result["labels"] = {str(i): n for i, n in
                                label_slots(read_vtable(library, address_point), unique).items()}
            return result
        result["typeinfo"] = hex(typeinfo)
        result["note"] = "typeinfo found, but no primary vtable (offset-to-top == 0) points at it"
        return result
    result["note"] = "name string found, but no typeinfo object points at it"
    return result


def uses_x2(library: Library, va: int, instructions: int = 24):
    """Does this function touch its third argument?

    continueDestroyBlock(BlockPos const&, unsigned char, bool* out) writes
    through x2; destroyBlock(BlockPos const&, unsigned char) never sees it.
    Returns (verdict, listing) where verdict is None when capstone is missing.
    """
    offset = library.va_to_offset(va)
    if offset is None:
        return None, []
    try:
        import capstone  # type: ignore
    except ImportError:
        return None, []

    blob = library.data[offset:offset + instructions * 4]
    disassembler = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_LITTLE_ENDIAN)
    listing = []
    verdict = False
    for instruction in disassembler.disasm(blob, va):
        listing.append(f"0x{instruction.address:x}: {instruction.mnemonic} {instruction.op_str}")
        if instruction.mnemonic in ("ret", "br"):
            break
        if re.search(r"\b[wx]2\b", instruction.op_str):
            verdict = True
    return verdict, listing


def derive_slot(library: Library, slots: list, labels: dict, disassemble: bool) -> dict:
    """Work out which slot is continueDestroyBlock, or explain why it cannot."""
    result = {
        "derived_slot": None,
        "confidence": "none",
        "reasoning": [],
        "candidates": [],
        "start_slot": None,
        "stop_slot": None,
    }

    by_label = {name: index for index, name in labels.items()}
    start = by_label.get("GameModeStartDestroyBlock")
    stop = by_label.get("GameModeStopDestroyBlock")
    result["start_slot"], result["stop_slot"] = start, stop

    if start is None or stop is None:
        result["reasoning"].append(
            "startDestroyBlock and stopDestroyBlock must both be labelled to bracket the "
            f"unknown slots (found start={start}, stop={stop}).")
        return result
    if stop <= start:
        result["reasoning"].append(
            f"stopDestroyBlock (slot {stop}) does not come after startDestroyBlock "
            f"(slot {start}), so they do not bracket anything.")
        return result

    between = list(range(start + 1, stop))
    if not between:
        result["reasoning"].append(
            f"no slots between startDestroyBlock ({start}) and stopDestroyBlock ({stop}); "
            "this build does not declare destroyBlock/continueDestroyBlock there.")
        return result

    # Bedrock declares, in order: startDestroyBlock, destroyBlock,
    # continueDestroyBlock, stopDestroyBlock. Two unknowns between two knowns.
    result["reasoning"].append(
        f"slots {between} sit between startDestroyBlock ({start}) and stopDestroyBlock ({stop}).")
    result["reasoning"].append(
        "Declaration order puts destroyBlock first and continueDestroyBlock second.")

    for index in between:
        entry = {"slot": index, "address": hex(slots[index]), "uses_x2": None}
        if disassemble:
            verdict, listing = uses_x2(library, slots[index])
            entry["uses_x2"] = verdict
            entry["disassembly"] = listing
        result["candidates"].append(entry)

    if len(between) != 2:
        result["confidence"] = "low"
        result["reasoning"].append(
            f"{len(between)} unlabelled slots between the anchors instead of the expected 2, "
            "so declaration order alone cannot pick one out.")
        return result

    destroy_slot, continue_slot = between
    x2 = {entry["slot"]: entry["uses_x2"] for entry in result["candidates"]}
    if x2.get(continue_slot) is True and x2.get(destroy_slot) is not True:
        result["confidence"] = "high"
        result["reasoning"].append(
            f"disassembly agrees: slot {continue_slot} writes through x2 (the bool* "
            f"out-parameter) and slot {destroy_slot} does not.")
        result["derived_slot"] = continue_slot
    elif all(value is None for value in x2.values()):
        result["confidence"] = "medium"
        result["reasoning"].append(
            "capstone is not installed, so the out-parameter check was skipped and the slot "
            "rests on declaration order alone. Install capstone to raise this to high.")
        result["derived_slot"] = continue_slot
    else:
        result["confidence"] = "low"
        result["reasoning"].append(
            f"disassembly CONTRADICTS declaration order (x2 usage: {x2}). Do not use either "
            "slot without reading both functions by hand.")
    return result


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("library", type=Path, help="path to libminecraftpe.so")
    parser.add_argument("--source", type=Path, default=DEFAULT_SOURCE,
                        help="Signatures.cpp to read the anchor patterns from (default: %(default)s)")
    parser.add_argument("--no-disasm", action="store_true",
                        help="skip the capstone out-parameter check")
    parser.add_argument("--json", type=Path, default=None, help="also write the report as JSON")
    arguments = parser.parse_args()

    if not arguments.library.is_file():
        print(f"error: {arguments.library} is not a file", file=sys.stderr)
        return 2
    if not arguments.source.is_file():
        print(f"error: {arguments.source} is not a file", file=sys.stderr)
        return 2

    try:
        library = Library(arguments.library.read_bytes(), arguments.library)
    except (ValueError, struct.error, IndexError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2

    print(f"library : {arguments.library}")
    print(f"size    : {arguments.library.stat().st_size:,} bytes")
    print(f"sha256  : {sha256_file(arguments.library)}")
    if library.build_id:
        print(f"build-id: {library.build_id}")
    print("pointer sections searched: "
          + ", ".join(f"{s.name} ({s.size:,} B)" for s in library.pointer_sections))
    print("pointer convention: "
          f"{'in-place addends' if not library.pointer_fixups else 'rela.dyn addends present'}")

    print("\nresolving anchor patterns from the shipped Signatures.cpp ...")
    anchors = resolve_anchors(library, arguments.source)
    unique = unique_addresses(anchors)
    for signature_id in ALL_ANCHOR_IDS:
        vas = anchors.get(signature_id, [])
        if len(vas) == 1:
            print(f"  {signature_id:<36} {hex(vas[0])}")
        elif not vas:
            print(f"  {signature_id:<36} NOT FOUND in this build")
        else:
            print(f"  {signature_id:<36} AMBIGUOUS ({len(vas)} matches: "
                  f"{', '.join(hex(v) for v in vas)})")

    problems: list = []
    notes: list = []

    # ---- locate both vtables from their anchors -------------------------
    located = {}
    for type_name, known in KNOWN_SLOTS.items():
        print(f"\n=== locating {type_name}'s vtable from its anchors ===")
        missing = [anchor for index, anchor in known.items() if anchor not in unique]
        if missing:
            problem = (f"{type_name}: cannot anchor a vtable because "
                       f"{', '.join(missing)} did not resolve uniquely")
            problems.append(problem)
            print(f"  {problem}")
            continue

        candidates = locate_vtables(library, unique, known)
        good = [entry for entry in candidates if entry["verified"]]
        for entry in candidates:
            status = "VERIFIED" if entry["verified"] else "rejected"
            print(f"  candidate address point {hex(entry['address_point'])}: {status}")
            for via in entry["found_via"]:
                print(f"    found via {via}")
            for mismatch in entry["mismatches"]:
                print(f"    mismatch: {mismatch}")
            if entry["verified"]:
                for index, value in enumerate(entry["slots"]):
                    if index in entry["labels"]:
                        print(f"      [{index:>3}] {hex(value)}  <- {entry['labels'][index]}")
        if not candidates:
            problem = (f"{type_name}: no pointer slot in "
                       f"{', '.join(s.name for s in library.pointer_sections)} holds "
                       f"{known[12]}'s address, so no vtable contains it")
            problems.append(problem)
            print(f"  {problem}")
            continue
        if not good:
            problem = (f"{type_name}: {len(candidates)} candidate table(s) found but none "
                       "satisfied every known slot number")
            problems.append(problem)
            print(f"  {problem}")
            continue
        if len(good) > 1:
            notes.append(f"{type_name}: {len(good)} tables satisfied the anchors; using "
                         f"{hex(good[0]['address_point'])}")
            print(f"  note: {len(good)} tables verified; using the first")
        located[type_name] = good[0]
        print(f"  -> vtable at {hex(good[0]['address_point'])}, "
              f"{len(good[0]['slots'])} code slots, anchors verified")

    # ---- derive the slot from the reference vtable ----------------------
    derivation = {"derived_slot": None, "confidence": "none", "reasoning": [], "candidates": []}
    reference = located.get(REFERENCE_TYPE)
    if reference is None:
        problems.append(f"{REFERENCE_TYPE}: no verified vtable, so no slot can be derived")
    else:
        print(f"\n=== deriving continueDestroyBlock from {REFERENCE_TYPE} ===")
        derivation = derive_slot(library, reference["slots"], reference["labels"],
                                 not arguments.no_disasm)
        for line in derivation["reasoning"]:
            print(f"  {line}")
        for candidate in derivation["candidates"]:
            verdict = candidate["uses_x2"]
            verdict_text = "unknown (no capstone)" if verdict is None else (
                "writes through x2" if verdict else "never touches x2")
            print(f"    candidate slot {candidate['slot']} @ {candidate['address']}: {verdict_text}")
            for line in candidate.get("disassembly", [])[:16]:
                print(f"      {line}")

    derived_slot = derivation.get("derived_slot")

    # ---- is the subclass inheriting that address or overriding it? ------
    inheritance = {}
    subclass = located.get(SUBCLASS_TYPE)
    if reference is not None and derived_slot is not None:
        print("\n=== inheritance at the derived slot ===")
        reference_address = reference["slots"][derived_slot]
        if subclass is None:
            inheritance[SUBCLASS_TYPE] = {
                "status": "unknown",
                "address": None,
                "note": "its vtable could not be located, so inheritance cannot be decided",
            }
            notes.append(f"{SUBCLASS_TYPE}: vtable not located; treat the subclass as unknown "
                         "and do not hook a second address on the strength of this report")
        elif derived_slot >= len(subclass["slots"]):
            inheritance[SUBCLASS_TYPE] = {
                "status": "out-of-range",
                "address": None,
                "note": f"its vtable has only {len(subclass['slots'])} slots",
            }
        else:
            address = subclass["slots"][derived_slot]
            inheritance[SUBCLASS_TYPE] = {
                "status": "inherited" if address == reference_address else "override",
                "address": hex(address),
                "note": ("same address as GameMode's, so one hook covers both"
                         if address == reference_address
                         else "a distinct function; it needs its own hook"),
            }
        for type_name, info in inheritance.items():
            print(f"  {type_name}: {info['status']} - {info['note']}"
                  + (f" ({info['address']})" if info["address"] else ""))

    # ---- RTTI route, reported as corroboration only ---------------------
    rtti = {}
    print("\n=== RTTI route (corroboration only; the derivation above does not need it) ===")
    for type_name in KNOWN_SLOTS:
        info = check_rtti(library, type_name, unique)
        rtti[type_name] = info
        occurrences = info["name_occurrences"]
        print(f"  {type_name}: {len(occurrences)} occurrence(s) of the name string")
        for occurrence in occurrences[:4]:
            va = hex(occurrence["va"]) if occurrence["va"] is not None else "no VA"
            print(f"    {va} in {occurrence['section']}, preceded by "
                  f"{occurrence['preceded_by']!r} ({'bare' if occurrence['nul_before'] else 'prefixed'})")
        if info["address_point"]:
            print(f"    typeinfo {info['typeinfo']} -> vtable {info['address_point']}")
            located_va = located.get(type_name, {}).get("address_point")
            if located_va is not None:
                agrees = int(info["address_point"], 16) == located_va
                print(f"    {'agrees' if agrees else 'DISAGREES'} with the anchor-derived "
                      f"vtable ({hex(located_va)})")
                if not agrees:
                    notes.append(f"{type_name}: the RTTI route points at a different table "
                                 f"({info['address_point']}) than the anchors "
                                 f"({hex(located_va)})")
        elif info["note"]:
            print(f"    not usable: {info['note']}")

    verified = not problems and derived_slot is not None

    report = {
        "library": str(arguments.library),
        "sha256": sha256_file(arguments.library),
        "build_id": library.build_id,
        "pointer_sections": [s.name for s in library.pointer_sections],
        "anchors": {k: [hex(v) for v in vs] for k, vs in anchors.items()},
        "types": {
            name: {
                "address_point": hex(info["address_point"]),
                "slot_count": len(info["slots"]),
                "labels": {str(k): v for k, v in info["labels"].items()},
                "found_via": info["found_via"],
            }
            for name, info in located.items()
        },
        "derivation": {k: v for k, v in derivation.items() if k != "candidates"},
        "candidates": [
            {k: v for k, v in candidate.items() if k != "disassembly"}
            for candidate in derivation["candidates"]
        ],
        "inheritance": inheritance,
        "rtti": {
            name: {k: v for k, v in info.items() if k != "name_occurrences"}
            | {"name_occurrences": info["name_occurrences"][:4]}
            for name, info in rtti.items()
        },
        "problems": problems,
        "notes": notes,
        "verified": verified,
        "paste": None,
    }

    print("\n" + "=" * 72)
    if not verified:
        print("NOT VERIFIED - nothing below may be pasted into Signatures.cpp.")
        print("A wrong vtable slot does not return a wrong value, it jumps into")
        print("whatever sits there and takes the game down, so an unverified slot")
        print("is worse than no slot at all.")
        for problem in problems:
            print(f"  - {problem}")
        if not problems and derived_slot is None:
            print("The anchors verified, but continueDestroyBlock could not be derived.")
            print("Read the candidate list above and settle it by hand.")
        # Dump the neighbourhood so the next report is actionable rather than a
        # bare refusal: whatever the real layout is, it is in these lines.
        for type_name, known in KNOWN_SLOTS.items():
            anchor_id = known[12]
            va = unique.get(anchor_id)
            if va is None:
                continue
            print(f"\n  diagnostic: pointer slots holding {anchor_id} ({hex(va)})")
            for slot in library.slots_holding(va)[:8]:
                print(f"    {hex(slot['va'])} in {slot['section']} ({slot['via']}), "
                      "neighbourhood:")
                for delta in range(-4, 5):
                    neighbour = library.pointer_at(slot["va"] + delta * 8)
                    if neighbour is None:
                        continue
                    kind = "code" if library.is_code(neighbour) else "data"
                    owner = next((key for key, value in unique.items() if value == neighbour), "")
                    print(f"      [{delta:+d}] {hex(neighbour)} {kind}"
                          + (f"  <- {owner}" if owner else ""))
    else:
        print(f"continueDestroyBlock is {REFERENCE_TYPE} vtable slot {derived_slot} "
              f"({derivation['confidence']} confidence).")
        overridden = inheritance.get(SUBCLASS_TYPE, {}).get("status") == "override"

        print("\nPaste into include/bedrocktools/sdk/offsets/Core.hpp, namespace VTable:")
        print()
        print(f"inline constexpr std::size_t GameModeContinueDestroyBlock = {derived_slot};")
        if overridden:
            print(f"inline constexpr std::size_t SurvivalModeContinueDestroyBlock = {derived_slot};")
        print()
        print("Paste into src/core/memory/Signatures.cpp, replacing the two inert entries:")
        print()
        print('    SignatureDefinition{SignatureId::GameModeContinueDestroyBlock, "", '
              '"8GameMode", bedrocktools::sdk::offsets::VTable::GameModeContinueDestroyBlock},')
        if overridden:
            print('    SignatureDefinition{SignatureId::SurvivalModeContinueDestroyBlock, "", '
                  '"12SurvivalMode", bedrocktools::sdk::offsets::VTable::'
                  'SurvivalModeContinueDestroyBlock},')
        else:
            print("    // SurvivalMode inherits this one, so leave its entry inert: hooking")
            print("    // the shared address twice would chain two detours over the same")
            print("    // instructions. Click Limiter covers both through the GameMode hook.")
        print()
        if not rtti.get(REFERENCE_TYPE, {}).get("address_point"):
            print("WARNING: the RTTI route did not resolve for this build, so the runtime")
            print("resolveVtableFunction() call the paste above relies on may return 0.")
            print("The slot number is still correct; report this back before wiring it up,")
            print("because the module may need to reach the address by scanning for the")
            print("startDestroyBlock pointer instead of through the typeinfo name.")
            print()
        print("Then re-run scripts/verify_signatures.py on the same library, and ship the")
        print("result only for a build listed in include/bedrocktools/sdk/GameBuild.hpp.")

        report["paste"] = {
            "GameModeContinueDestroyBlock": derived_slot,
            "SurvivalModeContinueDestroyBlock": derived_slot if overridden else None,
            "rtti_route_usable": bool(rtti.get(REFERENCE_TYPE, {}).get("address_point")),
        }

    for note in notes:
        print(f"\nnote: {note}")

    if arguments.json:
        arguments.json.write_text(json.dumps(report, indent=2), encoding="utf-8")
        print(f"\nreport written to {arguments.json}")

    return 0 if verified else 1


if __name__ == "__main__":
    raise SystemExit(main())
