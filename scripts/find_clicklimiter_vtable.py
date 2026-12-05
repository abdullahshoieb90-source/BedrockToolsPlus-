#!/usr/bin/env python3
"""Read the GameMode vtable slots Click Limiter needs out of one libminecraftpe.so.

Click Limiter paces every discrete click through hooks the mod already has. The
one thing those hooks cannot see is ``continueDestroyBlock``: the game calls it
itself, once per tick, while a break target is held down. Reaching it needs a
vtable slot, and a wrong slot is not a wrong value - it is a jump into whatever
sits there, which takes the game down (see include/bedrocktools/sdk/GameBuild.hpp).

So this script does not guess. It CALIBRATES:

  1. It resolves the byte patterns the mod already ships for the neighbouring
     GameMode interaction functions (startDestroyBlock, stopDestroyBlock,
     startBuildBlock, useItem, useItemAsAttack, useItemOn, interact, attack).
  2. It replicates pl::memory::resolveVtableFunction() exactly - same .rodata
     name lookup, same .data.rel.ro typeinfo scan, same primary-vtable rule - so
     what it reports is what the mod will resolve at runtime, not an
     approximation of it.
  3. It labels every vtable slot whose pointer equals one of those resolved
     addresses, then checks the two slots the source already hardcodes:
     VTable::GameModeUseItem == 12, and attack at 16 (attackKindFor()).
  4. Only when those anchors line up does it derive continueDestroyBlock from
     its position between the labelled startDestroyBlock and stopDestroyBlock,
     and corroborate the choice by disassembling the candidate: unlike
     destroyBlock, continueDestroyBlock takes a ``bool*`` out-parameter and so
     touches x2.
  5. For every other inspected type (normally SurvivalMode, which overrides some
     of these and inherits others) it reports what sits at the derived slot and
     whether that is the SAME address as GameMode's - inherited, so one hook
     covers both - or a distinct override that needs hooking separately.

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

# The type the slot is derived from. It is the only one the shipped patterns
# bracket on both sides: SurvivalMode has no stopDestroyBlock pattern of its own
# because it does not override that function (GameHooks.cpp hooks one address and
# tells the two apart with attackKindFor()).
REFERENCE_TYPE = "8GameMode"

# The two slot numbers the C++ already commits to. If a library disagrees with
# these, its vtable layout is not the one this SDK was read from and no slot may
# be trusted - which is exactly what makes the derivation below safe.
KNOWN_ANCHORS = {
    REFERENCE_TYPE: {12: "GameModeUseItem", 16: "GameModeAttack"},
    "12SurvivalMode": {16: "SurvivalModeAttack"},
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
    "12SurvivalMode": [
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

SHT_RELA = 4
R_AARCH64_RELATIVE = 0x403

# Mangled typeinfo names are a decimal length followed by exactly that many
# identifier characters. pl::memory keeps the length prefix (it strips only the
# "_ZTS" tag), so "8GameMode" is the name looked up here, not "GameMode".
# Both NULs are asserted rather than consumed: names sit back to back in .rodata
# separated by a single NUL, and consuming it would make every second name
# invisible to the scan.
MANGLED_NAME_RE = re.compile(
    rb"(?:(?<=\0)|^)([1-9]\d{0,2})([A-Za-z_][A-Za-z0-9_]*)(?=\0)")

# Names worth looking for by default. SurvivalMode does not contain "GameMode",
# so discovering one needle would silently skip the subclass whose inheritance
# decides whether Click Limiter arms one hook or two.
DISCOVERY_NEEDLES = ("GameMode", "SurvivalMode")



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

    # -- sections ---------------------------------------------------------

    def section(self, name: str):
        for section in self.sections:
            if section.name == name and section.size:
                return section
        return None

    def va_to_offset(self, va: int):
        for section in self.sections:
            if section.size and section.addr <= va < section.addr + section.size:
                return section.offset + (va - section.addr)
        return None

    def offset_to_va(self, offset: int):
        for section in self.sections:
            if section.size and section.offset <= offset < section.offset + section.size:
                return section.addr + (offset - section.offset)
        return None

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
        """The effective 64-bit pointer stored at a virtual address."""
        offset = self.va_to_offset(va)
        if offset is None or offset + 8 > len(self.data):
            return None
        in_place = struct.unpack_from("<Q", self.data, offset)[0]
        if in_place:
            return in_place
        return self.pointer_fixups.get(va)


def find_type_names(library: Library, needles=DISCOVERY_NEEDLES) -> dict:
    """Mangled typeinfo names in .rodata matching any of `needles`.

    Returns {mangled_name: VA of the stored string}, which is what a typeinfo
    object points at. The name keeps its length prefix ("8GameMode", not
    "GameMode") because that is the form resolveVtableFunction() is called with,
    and the form pl::memory searches .rodata for after stripping only "_ZTS".
    """
    if isinstance(needles, str):
        needles = (needles,)
    rodata = library.section(".rodata")
    if rodata is None:
        return {}
    blob = library.data[rodata.offset:rodata.offset + rodata.size]
    unique = {}
    for match in MANGLED_NAME_RE.finditer(blob):
        length, identifier = match.group(1), match.group(2)
        if len(identifier) != int(length):
            continue
        text = identifier.decode("ascii", "replace")
        if not any(needle in text for needle in needles):
            continue
        # match.start(1) is the VA of the length digit, i.e. of the whole mangled
        # name; the regex only matched it to validate the declared length.
        unique.setdefault(length.decode("ascii") + text, rodata.addr + match.start(1))
    return unique


def stored_pointer(library: Library, va: int) -> int:
    """The pointer a slot holds, reading a missing RELA addend as zero.

    The runtime resolver memcpys straight out of loaded memory, where every
    relocation has already been applied. This script reads the FILE, where a
    .rela.dyn build leaves the slot zero and keeps the addend in the relocation
    record - so both conventions have to be honoured to see the same values the
    game will see.
    """
    value = library.pointer_at(va)
    return 0 if value is None else value


def find_typeinfo(library: Library, table, name_va: int):
    """Replicates findTypeInfo(): the __type_info object that names this type."""
    for offset in range(8, table.size - 7, 8):
        va = table.addr + offset
        if stored_pointer(library, va) == name_va:
            return va - 8
    return None


def find_primary_vtable(library: Library, table, typeinfo_va: int):
    """Replicates findPrimaryVtableSlot()'s search for the address point.

    A vtable is [offset-to-top, typeinfo, fn0, fn1, ...]; the address point is
    the first function slot. Only offset-to-top == 0 qualifies, which is what
    makes it the PRIMARY vtable rather than a secondary base's.
    """
    for offset in range(8, table.size - 7, 8):
        va = table.addr + offset
        if stored_pointer(library, va) != typeinfo_va:
            continue
        if stored_pointer(library, va - 8) != 0:
            continue
        return va + 8
    return None


def read_vtable(library: Library, address_point: int, limit: int = 256) -> list:
    """Slot values from the address point, stopping at the first non-code entry."""
    slots = []
    for index in range(limit):
        value = library.pointer_at(address_point + index * 8)
        if value is None or not library.is_code(value):
            break
        slots.append(value)
    return slots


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


def label_slots(slots: list, anchors: dict) -> dict:
    """Map slot index -> the signature id whose address sits there."""
    by_address = {}
    for signature_id, vas in anchors.items():
        # Only an unambiguous pattern can label a slot; a pattern that matched
        # twice in this build says nothing reliable about either address.
        if len(vas) == 1:
            by_address[vas[0]] = signature_id
    return {index: by_address[value] for index, value in enumerate(slots) if value in by_address}


def check_anchors(labels: dict, type_name: str) -> list:
    """Compare the labelled slots against the numbers the C++ hardcodes."""
    problems = []
    for slot, expected in KNOWN_ANCHORS.get(type_name, {}).items():
        actual = labels.get(slot)
        if actual is None:
            problems.append(
                f"{type_name}: slot {slot} should be {expected}, but nothing labelled it "
                "(its pattern may not match this build).")
        elif actual != expected:
            problems.append(
                f"{type_name}: slot {slot} holds {actual}, but the C++ expects {expected} "
                "there - the vtable layout is NOT the one this SDK was read from.")
    return problems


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


def derive_reference_slot(library: Library, slots: list, labels: dict,
                          disassemble: bool) -> dict:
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


def describe_inheritance(reference_slots: list, derived_slot: int,
                         others: dict) -> dict:
    """For each other type, is the derived slot inherited or overridden?"""
    report = {}
    reference_address = reference_slots[derived_slot]
    for type_name, info in others.items():
        slots = info["slots"]
        if derived_slot >= len(slots):
            report[type_name] = {
                "status": "out-of-range",
                "address": None,
                "note": f"its vtable has only {len(slots)} slots",
            }
            continue
        address = slots[derived_slot]
        if address == reference_address:
            report[type_name] = {
                "status": "inherited",
                "address": hex(address),
                "note": "same address as GameMode's, so one hook covers both",
            }
        else:
            report[type_name] = {
                "status": "override",
                "address": hex(address),
                "note": "a distinct function; it needs its own hook",
            }
    return report


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("library", type=Path, help="path to libminecraftpe.so")
    parser.add_argument("--source", type=Path, default=DEFAULT_SOURCE,
                        help="Signatures.cpp to read the anchor patterns from (default: %(default)s)")
    parser.add_argument("--type", action="append", default=None, dest="types",
                        help="mangled typeinfo name to inspect (repeatable); default: discover "
                             "every *GameMode name in .rodata")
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

    table = library.section(".data.rel.ro")
    if table is None:
        print("error: no .data.rel.ro section; cannot locate a vtable", file=sys.stderr)
        return 2

    print(f"library : {arguments.library}")
    print(f"size    : {arguments.library.stat().st_size:,} bytes")
    print(f"sha256  : {sha256_file(arguments.library)}")
    if library.build_id:
        print(f"build-id: {library.build_id}")
    print("pointer convention in .data.rel.ro: "
          f"{'in-place addends' if not library.pointer_fixups else 'rela.dyn addends'}")

    discovered = find_type_names(library)
    # Accept either the mangled form ("8GameMode") or the bare class name
    # ("GameMode"), since resolveVtableFunction() takes both.
    type_names = arguments.types or sorted(discovered)
    type_names = [
        name if name in discovered
        else next((mangled for mangled in discovered
                   if mangled.split("?", 1)[-1].lstrip("0123456789") == name), name)
        for name in type_names
    ]
    print(f"\ndiscovered typeinfo names: {sorted(discovered) or 'none'}")
    if not type_names:
        print("error: no GameMode/SurvivalMode typeinfo name found; pass --type explicitly",
              file=sys.stderr)
        return 1

    print("\nresolving anchor patterns from the shipped Signatures.cpp ...")
    anchors = resolve_anchors(library, arguments.source)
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
    inspected: dict = {}

    for type_name in type_names:
        print(f"\n=== {type_name} ===")
        name_va = discovered.get(type_name)
        if name_va is None:
            print("  typeinfo name string not found in .rodata")
            problems.append(f"{type_name}: no typeinfo name string in .rodata")
            continue

        typeinfo_va = find_typeinfo(library, table, name_va)
        if typeinfo_va is None:
            print("  no typeinfo object references that name")
            problems.append(f"{type_name}: no typeinfo object found")
            continue

        vtable = find_primary_vtable(library, table, typeinfo_va)
        if vtable is None:
            print("  no primary vtable (offset-to-top == 0) references that typeinfo")
            problems.append(f"{type_name}: no primary vtable found")
            continue

        slots = read_vtable(library, vtable)
        labels = label_slots(slots, anchors)
        print(f"  typeinfo : {hex(typeinfo_va)}")
        print(f"  vtable   : {hex(vtable)} ({len(slots)} code slots)")
        for index, value in enumerate(slots):
            if index in labels:
                print(f"    [{index:>3}] {hex(value)}  <- {labels[index]}")

        anchor_problems = check_anchors(labels, type_name)
        problems.extend(anchor_problems)
        for problem in anchor_problems:
            print(f"  ANCHOR MISMATCH: {problem}")
        if not anchor_problems and type_name in KNOWN_ANCHORS:
            print("  anchors verified against the slots the C++ hardcodes")

        inspected[type_name] = {"typeinfo": typeinfo_va, "vtable": vtable,
                                "slots": slots, "labels": labels}

    # The slot is derived from the reference type only; the others are then
    # compared against it, which is what answers "does SurvivalMode override it".
    derivation = {"derived_slot": None, "confidence": "none", "reasoning": [], "candidates": []}
    reference = inspected.get(REFERENCE_TYPE)
    if reference is None:
        problems.append(f"{REFERENCE_TYPE}: could not be inspected, so no slot can be derived")
    else:
        print(f"\n=== deriving continueDestroyBlock from {REFERENCE_TYPE} ===")
        derivation = derive_reference_slot(library, reference["slots"], reference["labels"],
                                           not arguments.no_disasm)
        for line in derivation["reasoning"]:
            print(f"  {line}")
        for candidate in derivation["candidates"]:
            verdict = candidate["uses_x2"]
            verdict_text = "unknown (no capstone)" if verdict is None else (
                "writes through x2" if verdict else "never touches x2")
            print(f"    candidate slot {candidate['slot']} @ {candidate['address']}: {verdict_text}")
            for line in candidate.get("disassembly", [])[:12]:
                print(f"      {line}")

    others = {name: info for name, info in inspected.items() if name != REFERENCE_TYPE}
    inheritance = {}
    derived_slot = derivation.get("derived_slot")
    if reference is not None and derived_slot is not None and others:
        print("\n=== inheritance at the derived slot ===")
        inheritance = describe_inheritance(reference["slots"], derived_slot, others)
        for type_name, info in inheritance.items():
            print(f"  {type_name}: {info['status']} ({info['note']})")

    verified = not problems and derived_slot is not None

    report = {
        "library": str(arguments.library),
        "sha256": sha256_file(arguments.library),
        "build_id": library.build_id,
        "anchors": {k: [hex(v) for v in vs] for k, vs in anchors.items()},
        "types": {
            name: {
                "typeinfo": hex(info["typeinfo"]),
                "vtable": hex(info["vtable"]),
                "slot_count": len(info["slots"]),
                "labels": {str(k): v for k, v in info["labels"].items()},
            }
            for name, info in inspected.items()
        },
        "derivation": {k: v for k, v in derivation.items() if k != "candidates"},
        "candidates": [
            {k: v for k, v in candidate.items() if k != "disassembly"}
            for candidate in derivation["candidates"]
        ],
        "inheritance": inheritance,
        "problems": problems,
        "verified": verified,
        "paste": None,
    }

    print("\n" + "=" * 72)
    if not verified:
        print("NOT VERIFIED - nothing below may be pasted into Signatures.cpp.")
        if problems:
            print("A wrong vtable slot does not return a wrong value, it jumps into")
            print("whatever sits there and takes the game down, so an unverified slot")
            print("is worse than no slot at all.")
            for problem in problems:
                print(f"  - {problem}")
        if not problems and derived_slot is None:
            print("The anchors verified, but continueDestroyBlock could not be derived.")
            print("Read the candidate list above and settle it by hand.")
    else:
        print(f"continueDestroyBlock is {REFERENCE_TYPE} vtable slot {derived_slot} "
              f"({derivation['confidence']} confidence).")
        survival = inheritance.get("12SurvivalMode", {})
        overridden = survival.get("status") == "override"

        print("\nPaste into include/bedrocktools/sdk/offsets/Core.hpp, namespace VTable:")
        print()
        print(f"inline constexpr std::size_t GameModeContinueDestroyBlock = {derived_slot};")
        if overridden:
            survival_slot = None
            survival_info = inspected.get("12SurvivalMode")
            if survival_info and derived_slot < len(survival_info["slots"]):
                # The slot INDEX is the same; only the address differs, because
                # the two vtables share a declaration order.
                survival_slot = derived_slot
            print(f"inline constexpr std::size_t SurvivalModeContinueDestroyBlock = {survival_slot};")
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
        print("Then re-run scripts/verify_signatures.py on the same library, and ship the")
        print("result only for a build listed in include/bedrocktools/sdk/GameBuild.hpp.")

        report["paste"] = {
            "GameModeContinueDestroyBlock": derived_slot,
            "SurvivalModeContinueDestroyBlock": derived_slot if overridden else None,
        }

    if arguments.json:
        arguments.json.write_text(json.dumps(report, indent=2), encoding="utf-8")
        print(f"\nreport written to {arguments.json}")

    return 0 if verified else 1


if __name__ == "__main__":
    raise SystemExit(main())
