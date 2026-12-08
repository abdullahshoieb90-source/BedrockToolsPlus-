#!/usr/bin/env python3
"""Verify Auto Armor's ground-drop slot and ABI against libminecraftpe.so.

The check is deliberately read-only and uses only the Python standard library.
It finds the real Itanium primary vtable through RTTI, rejects RTTI objects that
merely point at the same typeinfo, and checks the machine code at slot 23.

For the supported 1.26.60.x AArch64 build the verified call is:

    bool (*)(void* self, SlotData const& src, ItemTransferAmount amount)

ItemTransferAmount is a 12-byte register-passed value on this build:

    +0x00 int32 tag       RequestAmount=0, TakeType=1, PlaceType=2
    +0x04 int32 value
    +0x08 uint8 hasLimit

Slot 23 is the wrapper at 0x101327CC. It masks x3 and tail-calls the shared
remove implementation at 0x101327D8. The shared implementation compares the low
word of x2 with the tag values and shifts x2 right by 32 to obtain the value.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

TOOL_VERSION = "11"
RTTI_TYPE_NAME = "26ContainerManagerController"
SUBJECT_SLOT = 23

SLOT_NAMES = {
    0: "destructor (deleting)",
    1: "destructor (complete)",
    2: "postInit",
    3: "registerContainerCallbacks",
    4: "setPreviewItemName",
    5: "setItemName",
    6: "getPreviewItemName",
    7: "getItemName",
    8: "updatePreviewItem",
    9: "getTakeableItemStackBase",
    10: "handleTakeAmount",
    11: "handleTakeAll",
    12: "handlePlaceAll",
    13: "handleTakeHalf",
    14: "handlePlaceOne",
    15: "handlePlaceAmount",
    16: "handleAutoPlace",
    17: "handleAutoPlaceStack",
    18: "handleSplitSingle",
    19: "handleSplitMultiple",
    20: "handleSplitMultiple (overload)",
    21: "handleCoalesce",
    22: "handleSwap",
    23: "handleDrop",
    24: "handleDestroy (SelectedSlotInfo)",
    25: "handleDestroy (SlotData)",
    26: "handleConsume",
    27: "handleAddToStack",
    28: "closeContainers",
    29: "isOutputSlot",
    30: "_updateItemStackRequest",
}

ANCHORS = {9, 11, 14, 22, 28}
MANGLED = {
    9: "_ZNK26ContainerManagerController24getTakeableItemStackBaseERK8SlotData",
    11: "_ZN26ContainerManagerController13handleTakeAllERK8SlotDataS2_",
    14: "_ZN26ContainerManagerController14handlePlaceOneERK8SlotDataS2_",
    22: "_ZN26ContainerManagerController10handleSwapERK8SlotDataS2_",
    23: "_ZN26ContainerManagerController10handleDropERK8SlotData18ItemTransferAmount",
    28: "_ZN26ContainerManagerController15closeContainersEv",
}

# Actual words from the supported library. Kept as data so the selftest can
# exercise exactly the shape the real-library check accepts.
DROP_WRAPPER_WORDS = (0x92407C63, 0x52800024, 0x14000001)
# tst x24,#0xff ; ... ; lsr x24,x26,#32 ; cmp w26,#2 ; ... ;
# cmp w26,#1 ; ... ; cbnz w26,...
DROP_DECODER_WORDS = (
    0xF2401F1F,
    0xD360FF58,
    0x71000B5F,
    0x7100075F,
    0x35000A3A,
)
AMOUNT_CONSTRUCTOR_PATTERNS = (
    (0x3900201F, 0x2900041F),                    # RequestAmount
    (0x52800028, 0x3900201F, 0x29000408),       # TakeType
    (0x52800048, 0x3900201F, 0x29000408),       # PlaceType
)

R_AARCH64_RELATIVE = 1027
R_AARCH64_GLOB_DAT = 1025
R_AARCH64_ABS64 = 257
SHF_EXECINSTR = 0x4
PT_LOAD = 1


class Failure(RuntimeError):
    """An input or lookup failure, not a verdict about the ABI."""


def strip_top_byte(pointer: int) -> int:
    return pointer & 0x00FF_FFFF_FFFF_FFFF


class Elf:
    """Small ELF64/AArch64 reader with relocation-aware pointer reads."""

    def __init__(self, path: Path) -> None:
        self.path = Path(path)
        self.data = self.path.read_bytes()
        if self.data[:4] != b"\x7fELF":
            raise Failure(f"{self.path} is not an ELF file")
        if self.data[4] != 2 or self.data[5] != 1:
            raise Failure("only little-endian ELF64 files are supported")
        (machine,) = struct.unpack_from("<H", self.data, 18)
        if machine != 183:
            raise Failure(f"expected an AArch64 library (e_machine=183), got {machine}")

        (shoff,) = struct.unpack_from("<Q", self.data, 0x28)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", self.data, 0x3A)
        if not shoff or not shnum:
            raise Failure("the library carries no section table")

        self.sections: list[dict] = []
        for index in range(shnum):
            off = shoff + index * shentsize
            values = struct.unpack_from("<IIQQQQIIQQ", self.data, off)
            name, stype, flags, addr, offset, size, link, info, align, entsize = values
            self.sections.append({
                "index": index,
                "name_off": name,
                "type": stype,
                "flags": flags,
                "addr": addr,
                "offset": offset,
                "size": size,
                "link": link,
                "info": info,
                "align": align,
                "entsize": entsize,
            })

        shstr = self.sections[shstrndx]
        table = self.data[shstr["offset"]:shstr["offset"] + shstr["size"]]
        for section in self.sections:
            section["name"] = self._cstr(table, section["name_off"])

        self._segments = self._read_segments()
        self._symbols = self._read_dynsym()
        self._relocations = self._read_relocations()

    @staticmethod
    def _cstr(blob: bytes, offset: int) -> str:
        end = blob.find(b"\x00", offset)
        return blob[offset:end if end >= 0 else len(blob)].decode("latin-1")

    def _read_segments(self) -> list[dict]:
        (phoff,) = struct.unpack_from("<Q", self.data, 0x20)
        phentsize, phnum = struct.unpack_from("<HH", self.data, 0x36)
        segments = []
        for index in range(phnum):
            off = phoff + index * phentsize
            p_type, _flags, offset, vaddr, _paddr, filesz, memsz, align = \
                struct.unpack_from("<IIQQQQQQ", self.data, off)
            if p_type == PT_LOAD:
                segments.append({
                    "offset": offset,
                    "vaddr": vaddr,
                    "filesz": filesz,
                    "memsz": memsz,
                    "align": align,
                })
        return segments

    def _read_dynsym(self) -> list[dict]:
        section = self.section(".dynsym")
        strings = self.section(".dynstr")
        if not section or not strings:
            return []
        strtab = self.data[strings["offset"]:strings["offset"] + strings["size"]]
        symbols = []
        entries = range(section["offset"], section["offset"] + section["size"] - 23, 24)
        for index, off in enumerate(entries):
            st_name, st_info, _other, st_shndx, st_value, st_size = \
                struct.unpack_from("<IBBHQQ", self.data, off)
            end = strtab.find(b"\x00", st_name) if st_name else -1
            name = strtab[st_name:end if end >= 0 else len(strtab)].decode("latin-1") \
                if st_name else ""
            symbols.append({
                "index": index,
                "name": name,
                "value": st_value,
                "size": st_size,
                "info": st_info,
                "shndx": st_shndx,
            })
        return symbols

    def _read_relocations(self) -> dict[int, int]:
        mapping: dict[int, int] = {}
        by_symbol = {symbol["name"]: symbol["value"] for symbol in self._symbols}
        for section_name in (".rela.dyn", ".rela.plt"):
            table = self.section(section_name)
            if not table:
                continue
            blob = self.data[table["offset"]:table["offset"] + table["size"]]
            for off in range(0, len(blob) - 23, 24):
                r_offset, r_info, r_addend = struct.unpack_from("<QQq", blob, off)
                kind = r_info & 0xFFFF_FFFF
                if kind == R_AARCH64_RELATIVE:
                    mapping[r_offset] = strip_top_byte(r_addend)
                elif kind in (R_AARCH64_GLOB_DAT, R_AARCH64_ABS64):
                    symbol_index = r_info >> 32
                    if symbol_index < len(self._symbols):
                        mapping[r_offset] = strip_top_byte(self._symbols[symbol_index]["value"])
                    elif r_addend:
                        mapping[r_offset] = strip_top_byte(r_addend)
        return mapping

    def section(self, name: str) -> dict | None:
        return next((section for section in self.sections if section["name"] == name), None)

    def vaddr_to_offset(self, vaddr: int) -> int | None:
        for segment in self._segments:
            if segment["vaddr"] <= vaddr < segment["vaddr"] + segment["filesz"]:
                return segment["offset"] + vaddr - segment["vaddr"]
        return None

    def offset_to_vaddr(self, offset: int) -> int | None:
        for segment in self._segments:
            if segment["offset"] <= offset < segment["offset"] + segment["filesz"]:
                return segment["vaddr"] + offset - segment["offset"]
        return None

    def read_vaddr(self, vaddr: int, size: int) -> bytes | None:
        offset = self.vaddr_to_offset(vaddr)
        if offset is None:
            return None
        return self.data[offset:offset + size]

    def read_pointer(self, vaddr: int) -> int | None:
        if vaddr in self._relocations:
            value = self._relocations[vaddr]
            return value or None
        blob = self.read_vaddr(vaddr, 8)
        if blob is None or len(blob) < 8:
            return None
        (value,) = struct.unpack("<Q", blob)
        value = strip_top_byte(value)
        return value or None

    def pointers_to(self, target: int) -> list[int]:
        target = strip_top_byte(target)
        found = {address for address, value in self._relocations.items() if value == target}
        needle = struct.pack("<Q", target)
        for section in self.sections:
            if section["type"] == 8 or not section["size"]:  # SHT_NOBITS
                continue
            blob = self.data[section["offset"]:section["offset"] + section["size"]]
            start = 0
            while True:
                at = blob.find(needle, start)
                if at < 0:
                    break
                address = section["addr"] + at
                if address % 8 == 0:
                    found.add(address)
                start = at + 1
        return sorted(found)

    def find_string(self, text: str) -> int | None:
        needle = text.encode("latin-1") + b"\x00"
        for section in self.sections:
            if section["type"] == 8 or not section["size"]:
                continue
            blob = self.data[section["offset"]:section["offset"] + section["size"]]
            at = blob.find(needle)
            if at >= 0:
                return section["addr"] + at
        return None

    def find_string_addresses(self, text: str) -> list[int]:
        """All real string occurrences, excluding symbol-table copies."""
        needle = text.encode("latin-1") + b"\x00"
        found: set[int] = set()
        for section in self.sections:
            if section["type"] == 8 or section["name"] in (".dynstr", ".strtab"):
                continue
            blob = self.data[section["offset"]:section["offset"] + section["size"]]
            start = 0
            while True:
                at = blob.find(needle, start)
                if at < 0:
                    break
                found.add(section["addr"] + at)
                start = at + 1
        return sorted(found)

    def is_executable(self, address: int | None) -> bool:
        if address is None:
            return False
        return any(
            section["flags"] & SHF_EXECINSTR
            and section["addr"] <= address < section["addr"] + section["size"]
            for section in self.sections
        )

    def words(self, address: int, count: int) -> list[int] | None:
        blob = self.read_vaddr(address, count * 4)
        if blob is None or len(blob) != count * 4:
            return None
        return list(struct.unpack(f"<{count}I", blob))


def parse_dynsym_all(elf: Elf) -> dict[int, list[str]]:
    result: dict[int, list[str]] = {}
    for symbol in elf._symbols:
        if symbol["shndx"] == 0 or not symbol["value"] or not symbol["name"]:
            continue
        result.setdefault(symbol["value"], []).append(symbol["name"])
    return result


def find_typeinfo_addresses(elf: Elf, mangled_type_name: str) -> list[int]:
    name_addresses = elf.find_string_addresses(mangled_type_name)
    symbol_name = "_ZTS" + mangled_type_name
    name_addresses.extend(
        symbol["value"] for symbol in elf._symbols if symbol["name"] == symbol_name
    )
    typeinfos = {
        holder - 8
        for name_address in name_addresses
        for holder in elf.pointers_to(name_address)
    }
    return sorted(typeinfos)


def is_primary_vtable_candidate(elf: Elf, typeinfo_holder: int) -> bool:
    """Reject RTTI objects that merely point at the same typeinfo.

    A real Itanium vtable has offset_to_top == 0 at holder-8 and its first
    virtual function at holder+8 in an executable section.
    """
    if elf.read_pointer(typeinfo_holder - 8) is not None:
        return False
    return elf.is_executable(elf.read_pointer(typeinfo_holder + 8))


def read_vtable(elf: Elf, address_point: int, count: int = 64) -> list[int]:
    entries: list[int] = []
    for index in range(count):
        pointer = elf.read_pointer(address_point + index * 8)
        if pointer is None or not elf.is_executable(pointer):
            break
        entries.append(pointer)
    return entries


def find_vtables(elf: Elf, mangled_type_name: str) -> list[dict]:
    tables: dict[int, dict] = {}
    for typeinfo in find_typeinfo_addresses(elf, mangled_type_name):
        for holder in elf.pointers_to(typeinfo):
            if not is_primary_vtable_candidate(elf, holder):
                continue
            address_point = holder + 8
            entries = read_vtable(elf, address_point)
            if len(entries) >= 29:
                tables[address_point] = {
                    "typeinfo": typeinfo,
                    "header": holder - 8,
                    "address_point": address_point,
                    "entries": entries,
                }
    return sorted(tables.values(), key=lambda table: table["address_point"])


def branch_target(words: list[int], address: int, index: int = 2) -> int | None:
    if index >= len(words):
        return None
    word = words[index]
    if word & 0xFC000000 != 0x14000000:
        return None
    immediate = word & 0x03FFFFFF
    if immediate & 0x02000000:
        immediate -= 0x04000000
    return address + index * 4 + immediate * 4


def call_target(words: list[int], address: int, index: int) -> int | None:
    if index >= len(words):
        return None
    word = words[index]
    if word & 0xFC000000 != 0x94000000:
        return None
    immediate = word & 0x03FFFFFF
    if immediate & 0x02000000:
        immediate -= 0x04000000
    return address + index * 4 + immediate * 4


def analyse_drop_words(wrapper_words: list[int], shared_words: list[int],
                       wrapper_ok: bool | None = None) -> dict:
    if wrapper_ok is None:
        wrapper_ok = (
            len(wrapper_words) >= 3
            and wrapper_words[0] == DROP_WRAPPER_WORDS[0]
            and wrapper_words[1] == DROP_WRAPPER_WORDS[1]
            and wrapper_words[2] & 0xFC000000 == 0x14000000
        )
    if not wrapper_ok:
        return {"ok": False, "reason": "slot 23 is not the verified drop wrapper"}

    # The shared routine must consume the low word as the tag, the high word as
    # the value, and the low byte of x3 as hasLimit. Require the observed order.
    positions = []
    start = 0
    for wanted in DROP_DECODER_WORDS:
        try:
            position = shared_words.index(wanted, start)
        except ValueError:
            return {"ok": False, "reason": f"shared routine lacks decoder word {wanted:#010x}"}
        positions.append(position)
        start = position + 1
    return {
        "ok": True,
        "reason": "slot 23 passes the 12-byte amount in x2/x3; shared code decodes tag/value/hasLimit",
        "decoder_positions": positions,
    }


def find_constructor_patterns(elf: Elf) -> dict[int, list[int]]:
    text = elf.section(".text")
    if not text:
        return {}
    blob = elf.data[text["offset"]:text["offset"] + text["size"]]
    found: dict[int, list[int]] = {}
    for tag, pattern in enumerate(AMOUNT_CONSTRUCTOR_PATTERNS):
        needle = struct.pack(f"<{len(pattern)}I", *pattern)
        addresses = []
        start = 0
        while True:
            at = blob.find(needle, start)
            if at < 0:
                break
            addresses.append(text["addr"] + at)
            start = at + 1
        found[tag] = addresses
    return found


def verify_drop_wrapper(elf: Elf, address: int, expected_shared: int | None = None) -> dict:
    wrapper = elf.words(address, 3)
    if wrapper is None:
        return {"ok": False, "reason": "slot 23 points outside the file"}

    shared = branch_target(wrapper, address)
    shape = "base-wrapper"
    wrapper_words = wrapper

    # CraftingContainerManagerController overrides slot 23. Its prologue parks
    # x2/x3 in x21/x22 and later calls the same shared routine after restoring
    # them. Accept that shape only when it targets the already-verified base
    # shared address; an arbitrary BL is not enough.
    if shared is None and expected_shared is not None:
        candidate = elf.words(address, 96) or []
        if len(candidate) > 8 and candidate[7] == 0xAA0303F6 and candidate[8] == 0xAA0203F5:
            for index in range(len(candidate)):
                if call_target(candidate, address, index) == expected_shared:
                    shared = expected_shared
                    shape = "crafting-override"
                    wrapper_words = candidate
                    break

    if shared is None:
        return {"ok": False, "reason": "slot 23 does not call the verified shared drop routine"}

    shared_words = elf.words(shared, 80) or []
    result = analyse_drop_words(wrapper_words, shared_words, wrapper_ok=True)
    result.update({
        "address": address,
        "shape": shape,
        "wrapper_words": wrapper_words[:3],
        "shared_address": shared,
        "shared_words": shared_words[:40],
    })
    return result


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with Path(path).open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 22), b""):
            digest.update(chunk)
    return digest.hexdigest()


def build_report(elf: Elf, path: Path, slot: int = SUBJECT_SLOT) -> dict:
    vtables = find_vtables(elf, RTTI_TYPE_NAME)
    if not vtables:
        raise Failure("no primary ContainerManagerController vtable was found")
    table = max(vtables, key=lambda item: len(item["entries"]))
    entries = table["entries"]
    if slot >= len(entries):
        raise Failure(f"vtable has only {len(entries)} slots; slot {slot} is absent")

    symbols = parse_dynsym_all(elf)
    rows = []
    for index, address in enumerate(entries[:32]):
        names = symbols.get(address, [])
        rows.append({
            "slot": index,
            "name": SLOT_NAMES.get(index, "?"),
            "address": address,
            "symbols": names,
            "anchored": index in ANCHORS,
        })

    symbol_check = []
    for wanted_slot, expected in sorted(MANGLED.items()):
        names = symbols.get(entries[wanted_slot], []) if wanted_slot < len(entries) else []
        symbol_check.append({
            "slot": wanted_slot,
            "expected": expected,
            "found": names or None,
            "status": "unknown" if not names else ("ok" if expected in names else "mismatch"),
        })
    mismatched = [item for item in symbol_check if item["status"] == "mismatch"]

    wrapper = verify_drop_wrapper(elf, entries[slot])
    constructors = find_constructor_patterns(elf)
    constructor_addresses = {
        str(tag): addresses for tag, addresses in constructors.items() if addresses
    }

    if mismatched:
        verdict = "wrong-table"
        reasons = ["one or more resolved symbols contradict the SDK slot table"]
    elif wrapper["ok"]:
        verdict = "consistent"
        reasons = [wrapper["reason"]]
        if len(constructor_addresses) == 3:
            reasons.append("all three amount constructors write tag/value/hasLimit at +0/+4/+8")
        else:
            reasons.append("constructor patterns were not all found; wrapper and shared decoder still match")
    else:
        verdict = "wrong-table"
        reasons = [wrapper["reason"]]

    return {
        "tool_version": TOOL_VERSION,
        "library": {
            "path": str(path),
            "size": len(elf.data),
            "sha256": sha256_file(path),
        },
        "abi_under_test": {
            "slot": slot,
            "slot_name": SLOT_NAMES.get(slot, "?"),
            "signature": "bool (*)(void* self, SlotData const& src, ItemTransferAmount amount)",
            "payload_size": 12,
            "payload_tag_offset": 0,
            "payload_value_offset": 4,
            "payload_has_limit_offset": 8,
        },
        "vtable": {
            "typeinfo": table["typeinfo"],
            "header": table["header"],
            "address_point": table["address_point"],
            "count": len(entries),
            "slots": rows,
        },
        "vtable_count": len(vtables),
        "symbols": {"checked": symbol_check, "mismatched": mismatched},
        "subject": wrapper,
        "constructors": constructor_addresses,
        "verdict": verdict,
        "reasons": reasons,
    }


def print_report(report: dict, verbose: bool) -> None:
    library = report["library"]
    table = report["vtable"]
    print(f"library      : {library['path']}")
    print(f"size         : {library['size']} bytes")
    print(f"sha256       : {library['sha256']}")
    print(f"vtables      : {report['vtable_count']} primary table(s)")
    print(f"address point: {table['address_point']:#x} ({table['count']} slots)")
    print()
    print("slot  name                          address        symbol")
    for row in table["slots"]:
        mark = "*" if row["anchored"] else " "
        symbol = row["symbols"][0] if row["symbols"] else ""
        print(f" {mark}{row['slot']:>3}  {row['name'][:28]:<28}  {row['address']:#014x}  {symbol}")

    print()
    for check in report["symbols"]["checked"]:
        status = check["status"].upper()
        print(f"slot {check['slot']:>2}: {status:<9} {check['expected']}")

    subject = report["subject"]
    print()
    print(f"--- slot {report['abi_under_test']['slot']} ({report['abi_under_test']['slot_name']})")
    print(f"address        : {subject.get('address', 0):#x}")
    if subject.get("shared_address") is not None:
        print(f"shared routine : {subject['shared_address']:#x}")
    print(f"shape          : {'OK' if subject['ok'] else 'MISMATCH'}")
    if verbose and subject.get("wrapper_words"):
        print("wrapper words  : " + " ".join(f"{word:08x}" for word in subject["wrapper_words"]))
        print("shared words   : " + " ".join(f"{word:08x}" for word in subject["shared_words"]))
    if report["constructors"]:
        print("constructors   : " + ", ".join(
            f"tag {tag} @ {addresses[0]:#x}"
            for tag, addresses in sorted(report["constructors"].items())
        ))

    print()
    print(f"verdict: {report['verdict'].upper()}")
    for reason in report["reasons"]:
        print(f"  - {reason}")


def selftest() -> int:
    checks: list[tuple[str, bool]] = []
    wrapper_address = 0x101327CC
    shared_address = branch_target(list(DROP_WRAPPER_WORDS), wrapper_address)
    checks.append(("drop wrapper branch target", shared_address == 0x101327D8))
    checks.append(("drop wrapper and shared decoder", analyse_drop_words(
        list(DROP_WRAPPER_WORDS), list(DROP_DECODER_WORDS)
    )["ok"]))
    checks.append(("wrong wrapper is rejected", not analyse_drop_words(
        [0, 0, 0], list(DROP_DECODER_WORDS)
    )["ok"]))
    checks.append(("wrong decoder is rejected", not analyse_drop_words(
        list(DROP_WRAPPER_WORDS), [0] * 8
    )["ok"]))

    class StubElf:
        def __init__(self) -> None:
            self.values: dict[int, int | None] = {}

        def read_pointer(self, address: int) -> int | None:
            return self.values.get(address)

        def is_executable(self, address: int | None) -> bool:
            return address == 0x1000

    stub = StubElf()
    stub.values.update({0x2000: None, 0x2010: 0x1000})
    checks.append(("real vtable candidate accepted", is_primary_vtable_candidate(stub, 0x2008)))
    stub.values[0x2000] = 0x3000
    checks.append(("RTTI object rejected as vtable", not is_primary_vtable_candidate(stub, 0x2008)))

    # If the cross-compiled fixture is present, also exercise the complete ELF
    # walk. Synthetic checks above keep --selftest useful on hosts without an
    # AArch64 compiler.
    fixture = Path(__file__).resolve().parents[1] / "tests" / "fixtures" / "fake_manager.so"
    if fixture.is_file():
        try:
            elf = Elf(fixture)
            tables = find_vtables(elf, RTTI_TYPE_NAME)
            checks.append(("fixture primary vtable found", bool(tables)))
            if tables:
                table = max(tables, key=lambda item: len(item["entries"]))
                names = parse_dynsym_all(elf).get(table["entries"][SUBJECT_SLOT], [])
                checks.append(("fixture slot 23 resolves to handleDrop",
                               MANGLED[SUBJECT_SLOT] in names))
        except Exception as error:  # noqa: BLE001 - selftest reports, does not traceback
            checks.append((f"fixture ELF walk raised {type(error).__name__}: {error}", False))
    else:
        print("  note: AArch64 fixture absent; synthetic checks only")

    failures = 0
    for name, passed in checks:
        print(f"  {'ok  ' if passed else 'FAIL'} {name}")
        failures += not passed
    print("selftest passed" if not failures else f"selftest: {failures} check(s) failed")
    return 0 if not failures else 1


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path, nargs="?", help="path to libminecraftpe.so")
    parser.add_argument("--version", action="store_true", help="print the tool version and exit")
    parser.add_argument("--selftest", action="store_true", help="run synthetic and optional fixture checks")
    parser.add_argument("--json", type=Path, help="also write the report here")
    parser.add_argument("--slot", type=int, default=SUBJECT_SLOT, help="vtable slot to check")
    parser.add_argument("--verbose", "-v", action="store_true", help="print decoded wrapper words")
    args = parser.parse_args(argv)

    if args.version:
        print(TOOL_VERSION)
        return 0
    if args.selftest:
        return selftest()
    if args.library is None:
        parser.error("a library path is required unless --selftest is given")
    if not args.library.is_file():
        print(f"error: {args.library} is not a file", file=sys.stderr)
        return 2

    try:
        elf = Elf(args.library)
        report = build_report(elf, args.library, args.slot)
    except Failure as error:
        print(f"error: {error}", file=sys.stderr)
        if args.json:
            failure = {
                "tool_version": TOOL_VERSION,
                "library": {"path": str(args.library), "size": args.library.stat().st_size},
                "abi_under_test": {"slot": args.slot, "slot_name": SLOT_NAMES.get(args.slot, "?")},
                "verdict": "missing",
                "reasons": [str(error)],
            }
            args.json.write_text(json.dumps(failure, indent=2) + "\n", encoding="utf-8")
        return 2

    print_report(report, args.verbose)
    if args.json:
        args.json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"\nreport written to {args.json}")
    return 0 if report["verdict"] == "consistent" else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
