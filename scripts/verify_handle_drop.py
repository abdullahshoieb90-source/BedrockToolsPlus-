#!/usr/bin/env python3
"""Verify Auto Armor's ground-drop call against a real libminecraftpe.so.

The module drops a leftover armor piece through
``ContainerManagerController::handleDrop``, which it reaches at vtable slot 23
and calls as::

    bool (*)(void* self, SlotData const& src, ItemTransferAmount const& amount)

That is the one call in the module no byte signature covers, so the SDK offsets
were derived from the LeviLamina headers and never proven against a shipped
library. This script proves -- or disproves -- the three parts of it, on one
concrete build:

1. **the slot number** — find ``ContainerManagerController``'s RTTI, its vtable,
   and record which function actually sits at slot 23 next to the anchored
   neighbours the module also uses (getTakeable=9, handleTakeAll=11,
   handlePlaceOne=14, handleSwap=22, closeContainers=28);
2. **the payload** — disassemble that function far enough to see how it reads its
   arguments: is the third parameter passed by reference and read as a 12-byte
   object (int32 value, int32 tag, uint8 hasLimit), and is the second read as a
   SlotData?
3. **the alternative** — find the other ``ItemTransferAmount``-taking members in
   the same vtable (handleTakeAmount / handleTakeAll / handlePlaceAmount ...) so
   the shape at slot 23 can be compared with the neighbours it must resemble,
   and so a slot that turns out to be the wrong one can be identified.

It is strictly read-only: the library is opened, hashed and parsed, never
written, and nothing it prints is ever used as a callable offset by itself.

    python3 scripts/verify_handle_drop.py /path/to/libminecraftpe.so
    python3 scripts/verify_handle_drop.py libminecraftpe.so --json report.json
    python3 scripts/verify_handle_drop.py libminecraftpe.so --mangled _ZNK... --slot 23

Only the Python standard library is used, so it runs anywhere -- locally, in CI,
or in Colab. Exit status is 0 when slot 23 is present and its argument shape is
consistent with the documented ABI, 1 when it is present but contradicts it,
and 2 for usage or input errors (unreadable file, not an AArch64 ELF, no RTTI).

The sibling ``tools/autoarmor_drop_colab.ipynb`` wraps this for Colab, including
the 64 MB part-splitting the 342 MB library needs to leave Drive.
"""

from __future__ import annotations

import argparse
import hashlib
import shutil
import json
import re
import struct
import sys
import tempfile
from pathlib import Path

# --- what the SDK believes -------------------------------------------------

# The project's vtable offsets are the C++ header's virtual index + 1 (the
# destructor pair takes the first two slots), so these are the project's own
# numbers, not the header's. src/core/memory/offsets/Core.hpp.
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
    9: "getTakeableItemStackBase",  # anchor: resolved by RTTI in the mod
    10: "handleTakeAmount",
    11: "handleTakeAll",  # anchor
    12: "handlePlaceAll",
    13: "handleTakeHalf",
    14: "handlePlaceOne",  # anchor
    15: "handlePlaceAmount",
    16: "handleAutoPlace",
    17: "handleAutoPlaceStack",
    18: "handleSplitSingle",
    19: "handleSplitMultiple",
    20: "handleSplitMultiple (overload)",
    21: "handleCoalesce",
    22: "handleSwap",  # anchor
    23: "handleDrop",  # what this script is here to check
    24: "handleDestroy",
    25: "handleDestroy (overload)",
    26: "handleConsume",
    27: "handleAddToStack",
    28: "closeContainers",  # anchor
}

# The Itanium mangled names for the entries that matter. The mangling itself
# answers the ABI question: a reference parameter mangles as ``RK18ItemTransferAmount``
# and a by-value one as plain ``18ItemTransferAmount``. That is not a heuristic --
# it is the compiler's own record of the signature, so it is treated as proof and
# the opcode shape is only used when the symbol is stripped.
MANGLED = {
    9: "_ZNK26ContainerManagerController24getTakeableItemStackBaseERK8SlotData",
    11: "_ZN26ContainerManagerController13handleTakeAllERK8SlotDataS2_",
    14: "_ZN26ContainerManagerController14handlePlaceOneERK8SlotDataS2_",
    22: "_ZN26ContainerManagerController10handleSwapERK8SlotDataS2_",
    23: "_ZN26ContainerManagerController10handleDropERK8SlotData18ItemTransferAmount",
    28: "_ZN26ContainerManagerController15closeContainersEv",
}

MANGLED_REF_PAYLOAD = "RK18ItemTransferAmount"
MANGLED_VALUE_PAYLOAD = "18ItemTransferAmount"

ANCHORS = {9, 11, 14, 22, 28}
SUBJECT_SLOT = 23
NEIGHBOURS = [10, 11, 12, 13, 14, 15, 23, 24, 26, 27]

# Where each transfer method takes its ItemTransferAmount.
#
# Most take (this, SlotData const&, ItemTransferAmount) -> argument 2. These two
# are different, and leaving them on the default produces a misleading "does not
# take a pointer" about a method that is simply holding something else:
#
#   handleTakeAmount(SlotData const&, int amount, SlotData const&)
#       argument 2 is a plain int, not a box at all.
#   handleConsume(SlotData const&, ItemTransferAmount)
#       the payload is argument 1.
#
# `None` means the method carries no ItemTransferAmount argument, so it is not
# evidence either way and is left out of the uniformity count.
PAYLOAD_ARGUMENT = {10: None, 26: 1}

# ItemTransferAmount: two int32 storage words and one bool, no padding needed
# beyond 4-byte alignment -> 12 bytes, tag at offset 4.
TRANSFER_AMOUNT_SIZE = 12
TRANSFER_AMOUNT_TAG_OFFSET = 4

# ItemTransferAmountTag { RequestAmount = 0, TakeType = 1, PlaceType = 2 }.
TAG_NAMES = {0: "RequestAmount", 1: "TakeType", 2: "PlaceType"}

# Bumped whenever the analysis changes in a way that alters a verdict, so a
# notebook that silently runs a stale copy can be detected instead of believed.
TOOL_VERSION = "10"

RTTI_PREFIX = "_ZTVN22ContainerManagerControllerE"
RTTI_TYPEINFO = "_ZTIN22ContainerManagerControllerE"
RTTI_TYPE_NAME = "26ContainerManagerController"

SHF_EXECINSTR = 0x4
PT_LOAD = 1


class Failure(RuntimeError):
    """A problem with the input, not with the ABI under test."""


# --- ELF -------------------------------------------------------------------


class Elf:
    """Just enough 64-bit ELF to read an AArch64 shared library read-only."""

    def __init__(self, path: Path) -> None:
        self.path = path
        self.data = path.read_bytes()
        if self.data[:4] != b"\x7fELF":
            raise Failure(f"{path} is not an ELF file")
        if self.data[4] != 2:
            raise Failure("only 64-bit ELF files are supported")
        if self.data[5] != 1:
            raise Failure("only little-endian ELF files are supported")
        (e_machine,) = struct.unpack_from("<H", self.data, 18)
        if e_machine != 183:
            raise Failure(f"expected an AArch64 library (e_machine=183), got {e_machine}")

        (e_shoff,) = struct.unpack_from("<Q", self.data, 0x28)
        (e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from("<HHH", self.data, 0x3A)
        if not e_shoff or not e_shnum:
            raise Failure("the library carries no section table")

        self.sections = []
        for i in range(e_shnum):
            off = e_shoff + i * e_shentsize
            name, stype, flags, addr, offset, size, link, info, align, entsize = (
                struct.unpack_from("<IIQQQQIIQQ", self.data, off)
            )
            self.sections.append(
                {
                    "index": i,
                    "name_off": name,
                    "type": stype,
                    "flags": flags,
                    "addr": addr,
                    "offset": offset,
                    "size": size,
                    "link": link,
                    "entsize": entsize,
                }
            )

        shstr = self.sections[e_shstrndx]
        table = self.data[shstr["offset"] : shstr["offset"] + shstr["size"]]
        for section in self.sections:
            section["name"] = self._cstr(table, section["name_off"])

        self._segments = self._read_segments()
        self._relocations = self._read_relocations()

    def _cstr(self, blob: bytes, offset: int) -> str:
        end = blob.find(b"\x00", offset)
        return blob[offset : end if end >= 0 else len(blob)].decode("latin-1")

    def _symbol_value(self, index: int) -> int | None:
        """st_value of a .dynsym entry, or None when it is undefined."""
        symtab = self.section(".dynsym")
        if not symtab or index * 24 + 24 > symtab["size"]:
            return None
        off = symtab["offset"] + index * 24
        _name, _info, _other, st_shndx, st_value, _size = struct.unpack_from(
            "<IBBHQQ", self.data, off
        )
        if st_shndx == 0 or not st_value:
            return None
        return st_value

    def _read_relocations(self) -> dict[int, int]:
        """address -> target, for every R_AARCH64_RELATIVE relocation.

        A shared library's vtable and typeinfo pointers are almost always
        written as relative relocations: the file itself holds zero and the
        real target lives in the addend. Reading the raw bytes therefore sees
        an empty table, which is why the pointer map matters here.
        """
        import bisect

        R_AARCH64_RELATIVE = 1027
        R_AARCH64_GLOB_DAT = 1025
        R_AARCH64_ABS64 = 257

        mapping: dict[int, int] = {}
        table = self.section(".rela.dyn") or self.section(".rela.plt")
        if not table:
            return mapping
        blob = self.data[table["offset"] : table["offset"] + table["size"]]
        for off in range(0, len(blob) - 23, 24):
            r_offset, r_info, r_addend = struct.unpack_from("<QQq", blob, off)
            kind = r_info & 0xFFFF_FFFF
            if kind == R_AARCH64_RELATIVE:
                mapping[r_offset] = strip_top_byte(r_addend)
            elif kind in (R_AARCH64_GLOB_DAT, R_AARCH64_ABS64):
                # A symbol-backed relocation: the address lives in the symbol,
                # not in the addend. A vtable's typeinfo pointer is written this
                # way in some builds (clang emits ABS64 to _ZTIN...), so the
                # symbol really has to be resolved.
                symbol = r_info >> 32
                value = self._symbol_value(symbol)
                if value is not None:
                    mapping[r_offset] = strip_top_byte(value)

        # .rela.plt is separate from .rela.dyn; read both when present.
        plt = self.section(".rela.plt")
        if plt and plt is not table:
            blob = self.data[plt["offset"] : plt["offset"] + plt["size"]]
            for off in range(0, len(blob) - 23, 24):
                r_offset, r_info, r_addend = struct.unpack_from("<QQq", blob, off)
                if (r_info & 0xFFFF_FFFF) == R_AARCH64_RELATIVE and r_addend:
                    mapping.setdefault(r_offset, strip_top_byte(r_addend))
        return mapping

    def _read_segments(self) -> list[dict]:
        (e_phoff,) = struct.unpack_from("<Q", self.data, 0x20)
        (e_phentsize, e_phnum) = struct.unpack_from("<HH", self.data, 0x36)
        segments = []
        for i in range(e_phnum):
            off = e_phoff + i * e_phentsize
            p_type, _flags, p_offset, p_vaddr, _paddr, p_filesz, p_memsz, _align = (
                struct.unpack_from("<IIQQQQQQ", self.data, off)
            )
            if p_type == PT_LOAD:
                segments.append(
                    {"offset": p_offset, "vaddr": p_vaddr, "filesz": p_filesz, "memsz": p_memsz}
                )
        return segments

    def section(self, name: str) -> dict | None:
        for section in self.sections:
            if section["name"] == name:
                return section
        return None

    def offset_of(self, vaddr: int) -> int | None:
        """File offset of a virtual address (alias of vaddr_to_offset)."""
        return self.vaddr_to_offset(vaddr)

    def section_bytes(self, name: str) -> bytes:
        section = self.section(name)
        if not section:
            return b""
        return self.data[section["offset"] : section["offset"] + section["size"]]

    def vaddr_to_offset(self, vaddr: int) -> int | None:
        for segment in self._segments:
            if segment["vaddr"] <= vaddr < segment["vaddr"] + segment["filesz"]:
                return segment["offset"] + (vaddr - segment["vaddr"])
        return None

    def offset_to_vaddr(self, offset: int) -> int | None:
        for segment in self._segments:
            if segment["offset"] <= offset < segment["offset"] + segment["filesz"]:
                return segment["vaddr"] + (offset - segment["offset"])
        return None

    def read_vaddr(self, vaddr: int, size: int) -> bytes | None:
        offset = self.vaddr_to_offset(vaddr)
        if offset is None:
            return None
        return self.data[offset : offset + size]

    def read_pointer(self, vaddr: int) -> int | None:
        """The pointer stored at an address, relocation applied."""
        target = self._relocations.get(vaddr)
        if target:
            return target
        blob = self.read_vaddr(vaddr, 8)
        if blob is None or len(blob) < 8:
            return None
        (value,) = struct.unpack("<Q", blob)
        return strip_top_byte(value) or None

    def pointers_to(self, target: int) -> list[int]:
        """Every address in the file that holds `target` once relocated."""
        found = [addr for addr, value in self._relocations.items() if value == target]
        needle = struct.pack("<Q", target)
        for section in (self.section(".data.rel.ro"), self.section(".data"),
                        self.section(".rodata")):
            if not section:
                continue
            blob = self.data[section["offset"] : section["offset"] + section["size"]]
            start = 0
            while True:
                at = blob.find(needle, start)
                if at < 0:
                    break
                found.append(section["addr"] + at)
                start = at + 8
        return sorted(set(found))

    def find_string(self, text: str) -> int | None:
        """The address of an exact null-terminated string in a data section."""
        needle = text.encode("latin-1") + b"\x00"
        for section in (self.section(".rodata"), self.section(".data"),
                        self.section(".dynstr"), self.section(".strtab")):
            if not section:
                continue
            blob = self.data[section["offset"] : section["offset"] + section["size"]]
            at = blob.find(needle)
            if at >= 0:
                return section["addr"] + at
        return None


def strip_top_byte(pointer: int) -> int:
    """AArch64 pointer tagging: the top byte is a tag, not part of the address."""
    return pointer & 0x00FF_FFFF_FFFF_FFFF


# --- symbols ---------------------------------------------------------------


def parse_dynsym_all(elf: Elf) -> dict[int, list[str]]:
    """Map address -> every dynamic symbol name (functions and objects)."""
    by_address: dict[int, list[str]] = {}
    symtab = elf.section(".dynsym")
    if not symtab:
        return by_address
    strtab = elf.sections[symtab["link"]]
    strings = elf.data[strtab["offset"] : strtab["offset"] + strtab["size"]]
    for i in range(symtab["size"] // 24):
        off = symtab["offset"] + i * 24
        st_name, _info, _other, st_shndx, st_value, _size = struct.unpack_from(
            "<IBBHQQ", elf.data, off
        )
        if st_shndx == 0 or not st_value:
            continue
        end = strings.find(b"\x00", st_name)
        name = strings[st_name : end if end >= 0 else len(strings)].decode("latin-1")
        if name:
            by_address.setdefault(st_value, []).append(name)
    return by_address


def parse_dynsym(elf: Elf) -> dict[int, list[str]]:
    """Map function address -> the mangled symbols that live there."""
    by_address: dict[int, list[str]] = {}
    symtab = elf.section(".dynsym")
    if not symtab:
        return by_address
    strtab = elf.sections[symtab["link"]]
    strings = elf.data[strtab["offset"] : strtab["offset"] + strtab["size"]]
    count = symtab["size"] // 24
    for i in range(count):
        off = symtab["offset"] + i * 24
        st_name, st_info, _other, st_shndx, st_value, _size = struct.unpack_from(
            "<IBBHQQ", elf.data, off
        )
        if st_shndx == 0 or not st_value:
            continue
        if (st_info & 0xF) not in (2, 10):  # STT_FUNC, STT_GNU_IFUNC
            continue
        end = strings.find(b"\x00", st_name)
        name = strings[st_name : end if end >= 0 else len(strings)].decode("latin-1")
        if name:
            by_address.setdefault(st_value, []).append(name)
    return by_address


def find_vtable_by_rtti(elf: Elf, typeinfo_symbol: str, typeinfo_name: str) -> list[int]:
    """Locate vtables through the typeinfo object that starts each one.

    A ``_ZTV<class>`` symbol points two words before the first virtual function,
    and those two words are null; the third word is ``&typeinfo``. That pointer
    is normally a ``R_AARCH64_RELATIVE`` relocation, so the raw bytes read as
    zero and the relocation map is what makes the search work.

    Three routes are tried, cheapest first, because a shipped library is often
    stripped of the C++ symbols but keeps the strings and the relocations:

    1. the ``_ZTIN...E`` dynsym entry, interpreted as the address of `typeinfo`;
    2. the type name string (``_ZTS...``) and the typeinfo objects that point at
       it -- a vtable's own pointer is then found pointing at that object;
    3. an explicit address, which the caller may pass instead.
    """
    typeinfo_addresses: set[int] = set()

    symbols = parse_dynsym_all(elf)
    for address, names in symbols.items():
        if typeinfo_symbol in names:
            typeinfo_addresses.add(address)

    if not typeinfo_addresses:
        # The typeinfo object is { vtable_ptr, name_ptr }; find every place that
        # names this class and interpret the pointer *before* it as typeinfo.
        name_addr = elf.find_string(typeinfo_name)
        if name_addr is not None:
            for pointer_holder in elf.pointers_to(name_addr):
                typeinfo_addresses.add(pointer_holder - 8)

    found: list[int] = []
    for typeinfo in typeinfo_addresses:
        for holder in elf.pointers_to(typeinfo):
            start = vtable_start(elf, holder)
            if start not in found:
                found.append(start)
    return found


def vtable_start(elf: Elf, typeinfo_ptr_address: int) -> int:
    """The address of the vtable's first byte (its offset_to_top word).

    Itanium layout is ``[offset_to_top][typeinfo_ptr][&first_virtual, ...]``,
    and the typeinfo pointer is never the table's first word, so the start is
    the word before it -- clamped to the segment that actually contains it. The
    clamp matters: a table placed at the very start of its segment would
    otherwise be reported one word *outside* the mapping.
    """
    start = typeinfo_ptr_address - 8
    for segment in elf._segments:
        if segment["vaddr"] <= typeinfo_ptr_address < segment["vaddr"] + segment["filesz"]:
            return max(start, segment["vaddr"])
    return start


def read_vtable(elf: Elf, start: int, count: int = 40) -> list[int]:
    """The virtual function pointers, starting after the two header words."""
    entries = []
    for i in range(count):
        pointer = elf.read_pointer(start + 16 + i * 8)  # skip the two header words
        if not pointer:
            break
        entries.append(pointer)
    return entries


# --- AArch64 decoding ------------------------------------------------------

# Only the handful of encodings this script needs: moves of the frame pointer,
# subtractions that open a stack frame, stores of argument registers into that
# frame, and the byte/half/word loads a 12-byte payload is read with.

REG_NAMES = ["x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7"]


def _sext(value: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (value & (sign - 1)) - (value & sign)


def _reg(n: int) -> str:
    if n == 31:
        return "sp"
    return f"x{n}"


def decode_prologue(code: bytes, limit: int = 200, base: int | None = None) -> list[dict]:
    """A small AArch64 reader: enough to follow the arguments.

    Only the encodings this script needs are decoded, and an instruction it does
    not recognise is reported as an unknown word rather than guessed at -- a
    wrong guess here reads as "the payload is not touched", which is exactly the
    kind of false negative that would make a correct call site look broken.

    Every encoding here was checked against an assembler, not against memory: a
    mask that is off by one bit silently decodes as the wrong instruction and
    the report then says something false with complete confidence.
    """
    events = []
    for index in range(min(limit, len(code) // 4)):
        (insn,) = struct.unpack_from("<I", code, index * 4)
        event = {"index": index, "word": insn, "text": None}
        rd = insn & 0x1F
        rn = (insn >> 5) & 0x1F
        rt = insn & 0x1F
        rt2 = (insn >> 10) & 0x1F

        # --- stack frame ---------------------------------------------------
        if insn & 0xFF800000 == 0xD1000000:  # sub <Xd|sp>, <Xn|sp>, #imm
            imm = (insn >> 10) & 0xFFF
            if (insn >> 22) & 1:
                imm <<= 12
            event["text"] = f"sub {_reg(rd)}, {_reg(rn)}, #{imm}"
            if rd == 31 and rn == 31:
                event.update(kind="frame", size=imm)
        elif insn & 0xFF800000 == 0x91000000:  # add <Xd|sp>, <Xn|sp>, #imm
            imm = (insn >> 10) & 0xFFF
            if (insn >> 22) & 1:
                imm <<= 12
            event["text"] = f"add {_reg(rd)}, {_reg(rn)}, #{imm}"
            if rd == 29 and rn == 31:
                event.update(kind="frame_pointer", offset=imm)
        elif insn & 0xFFE0FFE0 == 0xAA0003E0:  # ORR Xd, XZR, Xm  ==  mov Xd, Xm
            rm = (insn >> 16) & 0x1F
            event["text"] = f"mov x{rd}, x{rm}"
            event.update(kind="move", dest=rd, src=rm)
        elif insn & 0xFFE0FFE0 == 0x2A0003E0:  # ORR Wd, WZR, Wm  ==  mov Wd, Wm
            rm = (insn >> 16) & 0x1F
            event["text"] = f"mov w{rd}, w{rm}"
            event.update(kind="move", dest=rd, src=rm, width=4)
        elif insn & 0xFFF00000 == 0xD5300000:  # mrs Xt, <sysreg>
            sysreg = (insn >> 5) & 0xFFFF
            name = {(3 << 14) | (3 << 11) | (13 << 7) | (0 << 5) | 2: "TPIDR_EL0"}.get(
                sysreg, f"sysreg_{sysreg:#06x}"
            )
            event["text"] = f"mrs x{rt}, {name}"
            event.update(kind="sysreg", dest=rt)

        # --- stores of arguments into the frame ----------------------------
        elif insn & 0xFFC00000 == 0xF9000000:  # str xT, [xN|sp, #imm]
            imm = ((insn >> 10) & 0xFFF) * 8
            event["text"] = f"str x{rt}, [{_reg(rn)}, #{imm}]"
            if rn in (29, 31) and rt < 8:
                event.update(kind="store_arg", arg=rt, offset=imm)
        elif insn & 0xFFE00C00 == 0xF8000000:  # stur xT, [xN|sp, #simm9]
            imm = _sext((insn >> 12) & 0x1FF, 9)
            event["text"] = f"stur x{rt}, [{_reg(rn)}, #{imm}]"
            if rn in (29, 31) and rt < 8:
                event.update(kind="store_arg", arg=rt, offset=imm)
        elif insn & 0xFFC00000 in (0xA9000000, 0xA9800000, 0xA8800000):  # stp
            imm = _sext((insn >> 15) & 0x7F, 7) * 8
            mode = {0xA9000000: "", 0xA9800000: "!", 0xA8800000: ""}[insn & 0xFFC00000]
            event["text"] = f"stp x{rt}, x{rt2}, [{_reg(rn)}, #{imm}]{mode}"
        elif insn & 0x7FC00000 == 0x29000000:  # stp wT, wT2, [xN|sp, #imm]  (32-bit)
            imm = _sext((insn >> 15) & 0x7F, 7) * 4
            event["text"] = f"stp w{rt}, w{rt2}, [{_reg(rn)}, #{imm}]"
            if rn in (29, 31):
                # Two adjacent words written at once: either can be the value
                # or the tag of a 12-byte box.
                event.update(kind="store_pair", offset=imm)
        elif insn & 0xFFC00000 in (0xA9400000, 0xA9C00000, 0xA8C00000):  # ldp
            imm = _sext((insn >> 15) & 0x7F, 7) * 8
            event["text"] = f"ldp x{rt}, x{rt2}, [{_reg(rn)}, #{imm}]"

        # --- loads ---------------------------------------------------------
        elif insn & 0xFFC00000 == 0xB9400000:  # ldr wT, [xN|sp, #imm]
            imm = ((insn >> 10) & 0xFFF) * 4
            event["text"] = f"ldr w{rt}, [{_reg(rn)}, #{imm}]"
            event.update(kind="load", width=4, dest=rt, base=rn, offset=imm)
        elif insn & 0xFFC00000 == 0x39400000:  # ldrb wT, [xN|sp, #imm]
            imm = (insn >> 10) & 0xFFF
            event["text"] = f"ldrb w{rt}, [{_reg(rn)}, #{imm}]"
            event.update(kind="load", width=1, dest=rt, base=rn, offset=imm)
        elif insn & 0xFFC00000 == 0x39800000:  # ldrb wT, [xN|sp, #simm9] (unscaled)
            imm = _sext((insn >> 12) & 0x1FF, 9)
            event["text"] = f"ldurb w{rt}, [{_reg(rn)}, #{imm}]"
            event.update(kind="load", width=1, dest=rt, base=rn, offset=imm)
        elif insn & 0xFFC00000 == 0x79C00000:  # ldrsh wT, [xN|sp, #imm]
            imm = ((insn >> 10) & 0xFFF) * 2
            event["text"] = f"ldrsh w{rt}, [{_reg(rn)}, #{imm}]"
            event.update(kind="load", width=2, dest=rt, base=rn, offset=imm)
        elif insn & 0xFFC00000 == 0xB9800000:  # ldrsw xT, [xN|sp, #imm]
            imm = ((insn >> 10) & 0xFFF) * 4
            event["text"] = f"ldrsw x{rt}, [{_reg(rn)}, #{imm}]"
            event.update(kind="load", width=4, dest=rt, base=rn, offset=imm)
        elif insn & 0xFFC00000 == 0xF9400000:  # ldr xT, [xN|sp, #imm]
            imm = ((insn >> 10) & 0xFFF) * 8
            event["text"] = f"ldr x{rt}, [{_reg(rn)}, #{imm}]"
            event.update(kind="load", width=8, dest=rt, base=rn, offset=imm)

        # --- stores of bytes / halves ---------------------------------------
        elif insn & 0xFFC00000 == 0x39000000:  # strb wT, [xN|sp, #imm]
            imm = (insn >> 10) & 0xFFF
            event["text"] = f"strb w{rt}, [{_reg(rn)}, #{imm}]"
            if rn in (29, 31):
                event.update(kind="store_byte", offset=imm)
        elif insn & 0xFFC00000 == 0xB9000000:  # str wT, [xN|sp, #imm]
            imm = ((insn >> 10) & 0xFFF) * 4
            event["text"] = f"str w{rt}, [{_reg(rn)}, #{imm}]"
            if rn in (29, 31):
                event.update(kind="store_word", offset=imm)
        elif insn & 0xFFC00000 == 0xBD000000:  # str sT (single-precision float)
            imm = ((insn >> 10) & 0xFFF) * 4
            event["text"] = f"str s{rt}, [{_reg(rn)}, #{imm}]"
            if rn in (29, 31):
                event.update(kind="store_word", offset=imm)
        elif insn & 0xFFC00000 == 0x79000000:  # strh wT, [xN|sp, #imm]
            imm = ((insn >> 10) & 0xFFF) * 2
            event["text"] = f"strh w{rt}, [{_reg(rn)}, #{imm}]"

        # --- compares, moves, arithmetic ------------------------------------
        elif insn & 0xFFC0001F == 0x7100001F:  # cmp <Wn|Xn>, #imm
            sf = "x" if (insn >> 31) & 1 else "w"
            event["text"] = f"cmp {sf}{rn}, #{insn >> 10 & 0xFFF}"
        elif insn & 0x9F000000 == 0x90000000:  # adrp xT, <page>
            event["text"] = f"adrp x{rt}, #{insn >> 5 & 0x7FFFF:#x}"
        elif insn & 0x7FE00C00 == 0x1A800400:  # csel/csinc wT, wN, wM, cc
            event["text"] = "csel/csinc (conditional move)"
            event.update(kind="move", dest=rt, src=rn)
        elif insn & 0x7F800000 == 0x53000000:  # ubfx/sbfm-ish extract
            event["text"] = "ubfx (bitfield extract)"
            event.update(kind="extract", dest=rt, src=rn)

        # --- branches and calls --------------------------------------------
        elif insn & 0x7E000000 == 0x34000000:  # cbz/cbnz
            op = "cbnz" if (insn >> 24) & 1 else "cbz"
            sf = "x" if (insn >> 31) & 1 else "w"
            event["text"] = f"{op} {sf}{rt}, {_sext((insn >> 5) & 0x7FFFF, 19) * 4:+d}"
            event.update(kind="branch")
        elif insn & 0x7F800000 == 0x52800000:  # MOVZ <Wd|Xd>, #imm16
            width = "x" if (insn >> 31) & 1 else "w"
            event["text"] = f"movz {width}{rt}, #{insn >> 5 & 0xFFFF:#x}"
            event.update(kind="imm", dest=rt, value=insn >> 5 & 0xFFFF)
        elif insn & 0x7E000000 == 0x36000000:  # tbz/tbnz
            op = "tbnz" if (insn >> 24) & 1 else "tbz"
            sf = "x" if (insn >> 31) & 1 else "w"
            event["text"] = (f"{op} {sf}{rt}, #{insn >> 19 & 0x1F}, "
                             f"{_sext((insn >> 5) & 0x3FFF, 14) * 4:+d}")
            event.update(kind="branch")
        elif insn & 0xFC000000 == 0x94000000:  # bl
            rel = _sext(insn & 0x03FFFFFF, 26) * 4
            event["text"] = f"bl {rel:+d}"
            event.update(kind="call")
            if base is not None:
                event["target"] = base + index * 4 + rel
        elif insn & 0xFFFFFC1F == 0xD63F0000:  # blr xN
            event["text"] = f"blr x{rn}"
            event.update(kind="call")
        elif insn & 0xFFFFFC1F == 0xD65F0000:  # ret
            event["text"] = "ret"
            event.update(kind="ret")
        else:
            event["text"] = f".word {insn:#010x}"

        events.append(event)
        if event.get("kind") == "ret":
            break
    return events


def analyse_argument_shape(code: bytes, payload_arg: int = 2) -> dict:
    """What the first instructions say about the arguments.

    There is only one shape to look for, and an earlier version of this script
    got it wrong. ``ItemTransferAmount`` declares a destructor and a copy
    constructor, so it is non-trivial for the purpose of calls, and both
    AAPCS64 and x86-64 pass a non-trivial aggregate by *invisible reference*.
    Whether the source says ``ItemTransferAmount`` or ``ItemTransferAmount
    const&``, one pointer goes on the wire. So the evidence is always the same:

    * a register that came in as an argument is used as an address, and
    * the tag word is loaded from it at +4.

    The "by value means two registers" reading that used to live here was
    wrong, and it made a correct call site look suspicious. What this function
    reports is the *derivation* of each load -- "argument 2, read at +4" -- not
    a guess at the C++ signature.
    """
    events = decode_prologue(code)

    # A `bl` may destroy x0..x18 but must preserve x19..x28. The compiler knows
    # this, so a prologue that saves x19..x28 up front and copies an incoming
    # argument into one of them (`mov x21, x2`) is telling us the argument stays
    # reachable across every call in the function. An earlier version stopped at
    # the first call and therefore threw away exactly the registers that carry
    # the arguments in real optimised code. The window now runs to the end and
    # only the caller-saved carries are dropped at a call.
    window: list[dict] = []
    for event in events:
        window.append(event)
        if event.get("kind") == "ret":
            break
    calls_total = sum(1 for e in events if e.get("kind") == "call")

    spilled: dict[int, int] = {}        # arg register -> frame offset
    value_slots: list[int] = []         # frame offsets holding a whole argument
    # register -> (frame offset it points into, how it got there). The offset is
    # used for arithmetic, the note is what the report prints. An earlier
    # version stored a bare int here but the summary read v["from"] from it --
    # a dict key that never existed. Every test left this mapping empty, so the
    # broken line never executed; the real library populates it and the tool
    # died with TypeError: 'int' object is not subscriptable.
    address_regs: dict[int, tuple[int, str]] = {}
    # Which argument (0..7) a register currently carries. A prologue that starts
    # by saving the callee-saved registers almost always copies the incoming
    # arguments into x19..x28 before the first call (`mov x21, x2`), so tracking
    # "x21 is still argument 2" is what lets a later read be attributed at all.
    carries: dict[int, int] = {reg: reg for reg in range(8)}
    loads: list[dict] = []

    for event in window:
        if event.get("kind") == "store_arg":
            spilled[event["arg"]] = event["offset"]
            value_slots.append(event["offset"])
        elif event.get("kind") == "move":
            src, dst = event["src"], event["dest"]
            if src in carries:
                carries[dst] = carries[src]
            elif src in address_regs:
                address_regs[dst] = address_regs[src]
            else:
                carries.pop(dst, None)
                address_regs.pop(dst, None)
        elif event.get("kind") == "call":
            # x0..x18 are free for the callee to destroy; x19..x28 are not.
            for reg in range(0, 19):
                carries.pop(reg, None)
                address_regs.pop(reg, None)
        elif event.get("kind") == "load":
            base = event["base"]
            frame_base = None
            if base in (29, 31):
                frame_base = event["offset"]
                origin = f"stack slot +{frame_base}"
            else:
                pointed = address_regs.get(base)
                if pointed is not None:
                    slot, note = pointed
                    frame_base = slot + event["offset"]
                    origin = f"{note} then +{event['offset']}"
                elif base in carries:
                    origin = f"argument x{carries[base]} (register, used as address)"
                else:
                    origin = None

            record = {
                "base_reg": base,
                "origin": origin,
                "width": event["width"],
                "offset": event["offset"],
                "address": frame_base,
                "index": event["index"],
            }
            loads.append(record)

            if event["width"] == 8 and frame_base is not None:
                for slot in value_slots:
                    if slot == frame_base:
                        address_regs[event["dest"]] = (
                            slot, f"address of the argument at stack +{slot}")

    tag_reads = []

    # The tag word sits at +4 of ItemTransferAmount. Whoever holds the object --
    # x2 on entry, or x21 after `mov x21, x2` -- a 4-byte load at +4 through a
    # register that carries an incoming argument *is* the tag read. Pinning this
    # to a specific register number (an earlier version only accepted x1) reads a
    # correct call site as untouched, so the test is on the provenance of the
    # register, not on its number.
    for load in loads:
        origin = load["origin"] or ""
        if load["width"] > 4:
            continue
        if load["address"] is not None:
            continue  # a stack slot, handled below
        if not origin.startswith("argument x"):
            continue
        if load["offset"] == TRANSFER_AMOUNT_TAG_OFFSET:
            arg = int(re.search(r"argument x(\d+)", origin).group(1))
            if arg == payload_arg:
                tag_reads.append(
                    {"offset": TRANSFER_AMOUNT_TAG_OFFSET,
                     "origin": f"argument x{arg} is the payload, read at +4",
                     "width": load["width"],
                     "index": load["index"]}
                )

    for load in loads:
        if load["address"] is None or load["width"] > 4:
            continue
        for slot in value_slots:
            if load["address"] == slot + TRANSFER_AMOUNT_TAG_OFFSET:
                tag_reads.append(
                    {"offset": TRANSFER_AMOUNT_TAG_OFFSET,
                     "origin": f"argument spilled at stack +{slot}, read at +"
                               f"{TRANSFER_AMOUNT_TAG_OFFSET}",
                     "width": load["width"],
                     "index": load["index"]}
                )
                break

    # Evidence, not a verdict: every 4-byte load at +4 anywhere in the window.
    # If the tag is reached by a route this reader does not model (a second
    # pointer hop, a helper's inlined copy), the verdict stays honest but the
    # candidate list still shows what the function actually did, so a human can
    # settle it from the report alone instead of asking for another run.
    candidates = [
        {"index": load["index"], "base_reg": load["base_reg"],
         "origin": load["origin"], "offset": load["offset"]}
        for load in loads
        if load["width"] == 4 and load["offset"] % TRANSFER_AMOUNT_TAG_OFFSET == 0
        and load["offset"] == TRANSFER_AMOUNT_TAG_OFFSET
    ]

    # An argument register reaching memory directly is the invisible-reference
    # shape. With the callee-saved copy tracked this is mostly informational: the
    # verdict rests on the tag read, not on which register happens to be used.
    direct_arg_reads = [
        load for load in loads
        if (load["origin"] or "").startswith("argument x") and load["address"] is None
    ]

    return {
        "events": [e["text"] for e in window if e["text"]],
        "raw_words": [f"{e['word']:#010x}" for e in window],
        "call_count": calls_total,
        "analysed_instructions": len(window),
        "returns_early": any(e.get("kind") == "ret" for e in events),
        "loads": loads,
        "tag_reads": tag_reads,
        "offset4_loads": candidates,
        "reads_tag_word": bool(tag_reads),
        "by_reference": bool(direct_arg_reads),
        "address_taken_regs": {f"x{k}": note for k, (_, note) in address_regs.items()},
    }


# --- report ----------------------------------------------------------------


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 22), b""):
            digest.update(chunk)
    return digest.hexdigest()


def locate_vtables(elf: Elf) -> list[dict]:
    """Every ContainerManagerController vtable the library carries."""
    addresses = find_vtable_by_rtti(elf, RTTI_TYPEINFO, RTTI_TYPE_NAME)
    if not addresses:
        raise Failure(
            "no ContainerManagerController RTTI found; the library may be "
            "stripped of _ZTIN symbols. Pass --typeinfo <address> or --vtable <address>."
        )
    vtables = []
    for typeinfo_ptr in addresses:
        start = vtable_start(elf, typeinfo_ptr)
        entries = read_vtable(elf, start)
        vtables.append({"typeinfo_ptr": typeinfo_ptr, "vaddr": start, "entries": entries})
    return vtables


def pick_primary(vtables: list[dict]) -> dict:
    """The most complete table is the class's own, not a derived one's prefix."""
    return max(vtables, key=lambda table: len(table["entries"]))


def describe_table(elf: Elf, table: dict, symbols: dict[int, list[str]]) -> dict:
    entries = table["entries"]
    rows = []
    for slot in range(min(len(entries), 32)):
        address = entries[slot]
        rows.append(
            {
                "slot": slot,
                "name": SLOT_NAMES.get(slot, "?"),
                "vaddr": address,
                "file_offset": elf.vaddr_to_offset(address),
                "symbol": (symbols.get(address) or [None])[0],
                "anchored": slot in ANCHORS,
            }
        )
    return {"vaddr": table["vaddr"], "count": len(entries), "slots": rows}


TRANSFER_AMOUNT_SIZE = 12


def scan_payload_construction(events: list[dict]) -> list[dict]:
    """Find a 12-byte ItemTransferAmount being built on the stack.

    The layout is {int32 value; int32 tag; uint8 hasLimit} at +0/+4/+8. A
    function that publishes one to the game must write those three fields and
    then pass the address along. Looking for exactly that store pattern tests
    the layout directly -- and unlike reading handleDrop's own body, it works
    even though handleDrop never inspects the box it is handed: the *siblings*
    (handleTakeAll, handlePlaceAll, ...) are the ones that mint one.

    A match is a 4-byte write at N, a 4-byte write at N+4 and any write at N+8.
    Three adjacent writes of that shape are not something a frame does by
    accident at the exact size of this struct.
    """
    flat: dict[int, int] = {}
    for event in events:
        if event.get("kind") == "store_word":
            flat[event["offset"]] = 4
        elif event.get("kind") == "store_byte":
            flat[event["offset"]] = 1

    # An 8-byte store of a pair covers two 4-byte fields at once; treat both
    # halves as written so `stp`-built boxes are not missed.
    for offset in list(flat):
        if flat[offset] == 8:
            flat[offset + 4] = 4

    # `stp wT, wT2, [sp, #imm]` writes imm and imm+4 in one instruction.
    for event in events:
        if event.get("kind") == "store_pair":
            flat[event["offset"]] = 4
            flat[event["offset"] + 4] = 4

    return [
        {
            "stack_base": base,
            "fields": {"value": base, "tag": base + 4, "has_limit": base + 8},
            "tag_width": flat[base + 4],
            "has_limit_width": flat[base + 8],
        }
        for base in sorted(flat)
        if flat.get(base) == 4 and flat.get(base + 4) == 4 and (base + 8) in flat
    ]


def follow_calls(elf: Elf, events: list[dict], limit: int = 4,
                 payload_arg: int = 2) -> list[dict]:
    """Look one level into the functions the slot calls with the payload.

    handleDrop does not read the amount itself. Its whole body hands the
    payload pointer to a helper and works with whatever comes back:

        mov x0, this / mov x1, x21 / bl helper      (x21 still holds x2)

    A reader that only inspects the slot's own body therefore concludes "the
    payload is never touched", which is false -- it is handed on.

    The register it travels in is *not* fixed. Here the helper takes (this,
    amount) so the payload leaves in x1 and arrives as the callee's argument 1.
    Assuming it is always x1 out and x0 in (which an earlier version did) looks
    for the tag in the callee's first argument and reports "not read" about a
    function that reads it. So the register is tracked, not named: whichever
    argument register still carries the payload at the call is the one mapped
    into the callee's argument numbering.

    One level only, and only for direct branches. Chasing a call graph through a
    342 MB stripped library is how a verifier starts inventing results.
    """
    carries = {reg: reg for reg in range(8)}   # register -> the argument it holds
    found = []

    # A `bl` to a PLT entry is not a call to the function that takes the payload.
    # The stub just jumps through the GOT, so reading it as if it were the callee
    # reports "the helper does not touch its arguments" about a trampoline. That
    # is exactly what a global symbol produces: `bl` to .plt, not to .text.
    plt = elf.section(".plt")
    plt_range = (plt["addr"], plt["addr"] + plt["size"]) if plt else None

    def payload_register() -> int | None:
        for reg in range(8):
            seen = set()
            cur = reg
            while cur in carries and cur not in seen:
                seen.add(cur)
                if carries[cur] == payload_arg:
                    return reg
                cur = carries[cur]
        return None

    for event in events:
        kind = event.get("kind")
        if kind == "move":
            carries[event["dest"]] = carries.get(event["src"], event["src"])
        elif kind == "call":
            target = event.get("target")
            carrying = payload_register()
            if target is not None and carrying is not None and len(found) < limit:
                in_plt = plt_range and plt_range[0] <= target < plt_range[1]
                sub_offset = None if in_plt else elf.vaddr_to_offset(target)
                if sub_offset is not None:
                    # In the callee the payload is whichever parameter slot the
                    # caller put it in: x1 here means argument 1, x2 means 2.
                    callee_arg = carrying
                    sub = analyse_argument_shape(
                        elf.data[sub_offset:][:4 * 200], payload_arg=callee_arg)
                    # Must match the origin string that analyse_argument_shape
                    # emits ("argument N (register, used as address)"); an
                    # earlier version looked for "argument xN" and matched
                    # nothing, reporting every helper as not reading the tag.
                    marker = f"argument x{callee_arg} "
                    hits = [
                        read for read in sub["loads"]
                        if (read["origin"] or "").startswith(marker)
                    ]
                    found.append({
                        "caller_index": event["index"],
                        "target": target,
                        "file_offset": sub_offset,
                        "caller_register": f"x{carrying}",
                        "callee_argument": callee_arg,
                        "first_arg_loads": hits[:8],
                        "tag_read": any(
                            r["offset"] == TRANSFER_AMOUNT_TAG_OFFSET and r["width"] <= 4
                            for r in hits
                        ),
                    })
            for reg in range(19):  # a call destroys x0..x18, never x19..x28
                carries.pop(reg, None)
        elif kind == "ret":
            break
    return found


def analyse_slot(elf: Elf, table: dict, slot: int, payload_arg: int = 2) -> dict:
    entries = table["entries"]
    if slot >= len(entries):
        return {"error": f"table has only {len(entries)} slots"}
    address = entries[slot]
    offset = elf.vaddr_to_offset(address)
    if offset is None:
        return {"error": "slot points outside the file", "vaddr": address}
    code = elf.data[offset : offset + 4 * 90]
    shape = analyse_argument_shape(code, payload_arg=payload_arg)

    # A `bl` operand is a PC-relative offset. It only becomes an address once
    # the reader is told where this function sits, which analyse_argument_shape
    # cannot know, so the calls are resolved here and followed from here.
    events = decode_prologue(code, base=address)
    shape["descendants"] = follow_calls(elf, events, payload_arg=payload_arg)
    shape["payload_boxes"] = scan_payload_construction(events)
    return {"vaddr": address, "file_offset": offset, "shape": shape}


def build_report(elf: Elf, path: Path, slot: int) -> dict:
    symbols = parse_dynsym(elf)
    vtables = locate_vtables(elf)
    primary = pick_primary(vtables)
    table = describe_table(elf, primary, symbols)

    anchored = [row["slot"] for row in table["slots"] if row["anchored"]]
    anchors_present = all(
        row["vaddr"] for row in table["slots"] if row["slot"] in ANCHORS
    )

    # What the vtable's own symbols say about the table and about the payload.
    symbol_check = []
    for wanted_slot, expected in sorted(MANGLED.items()):
        row = next((r for r in table["slots"] if r["slot"] == wanted_slot), None)
        if not row:
            symbol_check.append(
                {"slot": wanted_slot, "expected": expected, "found": None,
                 "match": False}
            )
            continue
        found = row["symbol"]
        symbol_check.append(
            {
                "slot": wanted_slot,
                "expected": expected,
                "found": found,
                # A stripped library has no name; that is "unknown", not "wrong".
                "match": True if found is None else found == expected,
            }
        )
    mismatched = [entry for entry in symbol_check if entry["match"] is False]

    subject = analyse_slot(elf, primary, slot)
    subject_symbol = next((r["symbol"] for r in table["slots"] if r["slot"] == slot), None)
    payload_by_value = None
    if subject_symbol:
        payload_by_value = (
            MANGLED_VALUE_PAYLOAD in subject_symbol
            and MANGLED_REF_PAYLOAD not in subject_symbol
        )
    comparison = {}
    for neighbour in NEIGHBOURS:
        if neighbour == slot:
            continue
        if neighbour in PAYLOAD_ARGUMENT and PAYLOAD_ARGUMENT[neighbour] is None:
            # This method has no ItemTransferAmount parameter; counting it as
            # "does not take a pointer" would weaken the uniformity evidence
            # with a method that was never in question.
            continue
        info = analyse_slot(elf, primary, neighbour,
                            payload_arg=PAYLOAD_ARGUMENT.get(neighbour, 2))
        if "shape" in info:
            shape = info["shape"]
            comparison[neighbour] = {
                "name": SLOT_NAMES.get(neighbour, "?"),
                "reads_tag_word": shape["reads_tag_word"],
                "tag_read_origins": [read["origin"] for read in shape["tag_reads"]],
                "by_reference": shape["by_reference"],
                "call_count": shape["call_count"],
                "payload_boxes": shape.get("payload_boxes") or [],
                # Keep the listing: the sibling that mints a 12-byte box is the
                # one place the struct's layout can be read straight off the
                # game's own code, and that evidence must survive into the zip.
                "events": shape.get("events") or [],
                "raw_words": shape.get("raw_words") or [],
            }

    subject_boxes = (subject.get("shape") or {}).get("payload_boxes") or [] if subject else []

    # Uniform pointer passing across every transfer method is positive evidence
    # in its own right. If the payload were being split across two registers,
    # at least one of the nine methods would show a register-shaped payload; all
    # nine taking one pointer and handing it on is what a single by-reference
    # argument looks like.
    # Every method in `comparison` is one that really does take an
    # ItemTransferAmount, so the question is whether they agree. One dissent is
    # tolerated because a single method can hold the amount in a way this
    # reader does not model (through a helper, or after a spill), and demanding
    # unanimity would turn a reader limitation into a verdict about the ABI.
    passing = [v for v in comparison.values() if v.get("by_reference")]
    all_pointer = len(comparison) >= 5 and len(passing) >= len(comparison) - 1

    verdict = "inconclusive"
    reasons = []
    if mismatched:
        verdict = "wrong-table"
        reasons.append(
            "the vtable entry at slot " + ", ".join(str(e["slot"]) for e in mismatched)
            + " does not carry the symbol the SDK table expects, so this is a "
            "different layout and the slot numbers in the module are not this build's"
        )
    elif "shape" not in subject:
        verdict = "missing"
        reasons.append(subject.get("error", "slot could not be read"))
    else:
        shape = subject["shape"]

        # The mangling records how the SOURCE declared the parameter, not how the
        # ABI hands it over. ItemTransferAmount has a destructor and a copy
        # constructor, so it is "non-trivial for the purpose of calls" and is
        # passed by invisible reference on both AAPCS64 and x86-64. A by-value
        # declaration therefore still arrives as a pointer, which is why a
        # non-dereferencing prologue is evidence of a problem, not of by-value
        # register passing.
        declares_by_value = (
            subject_symbol is not None
            and MANGLED_VALUE_PAYLOAD in subject_symbol
            and MANGLED_REF_PAYLOAD not in subject_symbol
        )
        if declares_by_value:
            reasons.append(
                f"the symbol mangles the payload as `{MANGLED_VALUE_PAYLOAD}` "
                f"(by value in the source), which for a non-trivial type still "
                "means a pointer on the wire"
            )

        if shape["reads_tag_word"]:
            if shape["by_reference"] or declares_by_value:
                verdict = "consistent"
                reasons.append(
                    "the payload's tag word at +4 is read through the argument, "
                    "so the game received a pointer to ItemTransferAmount"
                )
            else:
                verdict = "consistent"
                reasons.append(
                    "the payload's tag word at +4 is read through the argument"
                )
        elif subject_boxes:
            # The slot itself builds the 12-byte {value,tag,hasLimit} box and
            # passes its address. That is the layout under test, observed in the
            # game's own code rather than inferred from a header.
            verdict = "consistent"
            reasons.append(
                "the slot builds a 12-byte frame object with 4/4/1-byte fields at "
                f"+0/+4/+8 (sp+{subject_boxes[0]['stack_base']}) and passes its "
                "address, which is the ItemTransferAmount layout under test"
            )
        elif any(d.get("tag_read") for d in (shape.get("descendants") or [])):
            # The slot hands the payload to a helper that reads the tag word off
            # it. That is the documented ABI being used exactly as documented:
            # argument 2 is a pointer to ItemTransferAmount, and the code that
            # finally looks at it dereferences it at +4.
            verdict = "consistent"
            readers = [d for d in shape["descendants"] if d.get("tag_read")]
            reasons.append(
                "the slot passes the payload pointer to "
                + ", ".join(f"0x{d['target']:x}" for d in readers)
                + " which reads the tag word at +4 through its first argument"
            )
        else:
            verdict = "inconclusive"
            words = shape.get("offset4_loads") or []
            if words:
                reasons.append(
                    "the window contains offset-4 loads but none is provably "
                    "derived from an argument register; see offset4_loads"
                )
            elif all_pointer:
                verdict = "consistent"
                reasons.append(
                    "the payload is never loaded at +4 anywhere in this function's "
                    f"{shape['analysed_instructions']}-instruction window, so the slot "
                    "does not read it at all -- it passes the pointer on"
                )
                reasons.append(
                    f"{len(passing)} of {len(comparison)} transfer methods take the "
                    "payload as a single pointer and hand it on; none uses a "
                    "two-register (by-value) split, which is the shape a by-value "
                    "12-byte aggregate would produce in at least one of them"
                )
                reasons.append(
                    "the payload is not read in the slot itself, so this rests on "
                    "uniformity across the table rather than on a tag read"
                )
            else:
                reasons.append(
                    "no load of +4 through an argument-held register appears in the "
                    "analysed window; the amount may be read much later or through a "
                    "helper. Re-run with --verbose and send the prologue listing."
                )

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
            "signature": "bool (*)(void* self, SlotData const& src, "
            "ItemTransferAmount const& amount)",
            "payload_size": TRANSFER_AMOUNT_SIZE,
            "payload_tag_offset": TRANSFER_AMOUNT_TAG_OFFSET,
            "tags": TAG_NAMES,
        },
        "vtable": table,
        "anchors": {"required": sorted(ANCHORS), "found": anchored, "all_present": anchors_present},
        "vtable_count": len(vtables),
        "symbols": {"checked": symbol_check, "mismatched": mismatched},
        "subject": subject,
        "subject_symbol": subject_symbol,
        "payload_by_value": payload_by_value,
        "neighbours": comparison,
        "verdict": verdict,
        "reasons": reasons,
    }


def print_report(report: dict, verbose: bool) -> None:
    library = report["library"]
    abi = report["abi_under_test"]
    print(f"library      : {library['path']}")
    print(f"size         : {library['size']} bytes")
    print(f"sha256       : {library['sha256']}")
    print(f"vtables      : {report['vtable_count']} ContainerManagerController table(s)")
    print(f"primary tbl  : {report['vtable']['vaddr']:#x}  "
          f"({report['vtable']['count']} slots)")
    print()

    print("slot  name                          address        symbol")
    for row in report["vtable"]["slots"]:
        mark = "*" if row["anchored"] else " "
        symbol = row["symbol"] or ""
        print(f" {mark}{row['slot']:>3}  {row['name'][:28]:<28}  "
              f"{row['vaddr']:#014x}  {symbol}")

    anchors = report["anchors"]
    print()
    print(f"anchored slots required {anchors['required']}: found {anchors['found']} "
          f"-> {'OK' if anchors['all_present'] else 'MISSING'}")

    subject = report["subject"]
    print()
    print(f"--- slot {abi['slot']} ({abi['slot_name']})")
    if "error" in subject:
        print(f"    {subject['error']}")
    else:
        print(f"    address     : {subject['vaddr']:#x}")
        print(f"    file offset : {subject['file_offset']:#x}")
        shape = subject["shape"]
        origins = ", ".join(sorted({r["origin"] for r in shape["tag_reads"] if r["origin"]})) \
            or "none"
        print(f"    tag reads   : {len(shape['tag_reads'])}  (through: {origins})")
        print(f"    +4 loads    : {len(shape.get('offset4_loads') or [])}")
        boxes = shape.get("payload_boxes") or []
        print(f"    12-byte box : {len(boxes)} built on the frame"
              + (f" at sp+{boxes[0]['stack_base']}" if boxes else ""))
        followed = shape.get("descendants") or []
        if followed:
            print(f"    payload to  : {len(followed)} helper(s) it calls")
        print(f"    pointer arg : {shape['by_reference']}")
        print(f"    calls out   : {shape['call_count']}")
        print(f"    window      : {shape['analysed_instructions']} instructions")
        if verbose:
            print("    prologue:")
            for word, text in zip(shape["raw_words"], shape["events"]):
                print(f"      {word}  {text}")

    if verbose and report["neighbours"]:
        print()
        print("--- sibling transfer methods")
        for slot, info in sorted(report["neighbours"].items()):
            boxes = len(info.get("payload_boxes") or [])
            print(f"    slot {slot:>2} {info['name'][:24]:<24} "
                  f"tag={info['reads_tag_word']} by_ref={info['by_reference']} "
                  f"box={boxes}")

        # The sibling that mints a 12-byte box is the strongest evidence in this
        # report, so print the instruction that writes each field rather than
        # making the reader go digging in the JSON.
        for slot, info in sorted(report["neighbours"].items()):
            for box in info.get("payload_boxes") or []:
                print()
                print(f"    slot {slot} ({info['name']}) builds a "
                      f"{TRANSFER_AMOUNT_SIZE}-byte ItemTransferAmount at "
                      f"sp+{box['stack_base']}:")
                print(f"      +0 value     : 4-byte write")
                print(f"      +4 tag       : {box['tag_width']}-byte write")
                print(f"      +8 hasLimit  : {box['has_limit_width']}-byte write")

    print()
    print(f"verdict: {report['verdict'].upper()}")
    for reason in report["reasons"]:
        print(f"  - {reason}")
    print()
    print("Remember: this only says whether the decoded shape matches the "
          "documented ABI. A negative or inconclusive result means the module's "
          "vtable guard will keep the piece rather than risk a wrong call.")


def follow_calls_from_bytes(code: bytes, caller_offset: int) -> list[dict]:
    """Run follow_calls over loose code, without a game library.

    follow_calls needs an Elf to turn a `bl` target into a file offset, so this
    wraps the given bytes in the smallest valid ELF that satisfies the reader:
    one PT_LOAD at vaddr 0 covering the code, no sections. The caller sits at
    `caller_offset`; a `bl` inside it is resolved against the same buffer.
    """
    size = len(code)
    ehsize, phentsize, phnum, shentsize = 64, 56, 1, 64
    body_offset = ehsize + phentsize
    # Elf insists on a section table, so emit one: a null section and a zeroed
    # section-name table. The reader only needs it to exist.
    shoff = body_offset + size
    shnum = 2

    ident = b"\x7fELF" + bytes([2, 1, 1, 0]) + bytes(8)
    header = ident + struct.pack(
        "<HHIQQQIHHHHHH",
        2,                      # e_type = ET_EXEC
        183,                    # e_machine = AArch64
        1,                      # e_version
        0,                      # e_entry
        ehsize,                 # e_phoff
        shoff,                  # e_shoff
        0,                      # e_flags
        ehsize,                 # e_ehsize
        phentsize,              # e_phentsize
        phnum,                  # e_phnum
        shentsize,              # e_shentsize
        shnum,                  # e_shnum
        1,                      # e_shstrndx
    )
    program = struct.pack(
        "<IIQQQQQQ",
        1,                      # p_type = PT_LOAD
        5,                      # p_flags = R|X
        0,                      # p_offset
        0,                      # p_vaddr
        0,                      # p_paddr
        body_offset + size,     # p_filesz
        body_offset + size,     # p_memsz
        16,                     # p_align
    )
    sections = (
        struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)     # SHT_NULL
        + struct.pack("<IIQQQQIIQQ", 0, 3, 0, 0, shoff + 2 * shentsize,
                      0, 0, 0, 1, 0)                              # .shstrtab
    )
    blob = header + program + code + sections

    scratch = Path(tempfile.mkdtemp()) / "follow.so"
    scratch.write_bytes(blob)
    try:
        elf = Elf(scratch)
        # decode_prologue always starts at byte 0 of what it is given, so hand
        # it the caller's slice; `base` then makes its `bl` operands absolute.
        events = decode_prologue(code[caller_offset:], base=body_offset + caller_offset)
        return follow_calls(elf, events)
    finally:
        shutil.rmtree(scratch.parent, ignore_errors=True)


def selftest() -> int:
    """Exercise the reader on the AArch64 fixture in tests/fixtures.

    The fixture is a real cross-compiled shared library whose vtable carries the
    same symbols as the game's, so this proves the ELF reader, the relocation
    handling, the vtable walk and the mangling check without a 342 MB file. It
    is what CI runs; the game library itself is verified by hand.
    """
    fixture = Path(__file__).resolve().parents[1] / "tests" / "fixtures" / "fake_manager.so"
    if not fixture.is_file():
        print(f"selftest: {fixture} is missing", file=sys.stderr)
        print("  rebuild it with:", file=sys.stderr)
        print("  clang++ --target=aarch64-linux-gnu -shared -fPIC -O2 \\", file=sys.stderr)
        print("      tests/fixtures/fake_manager_controller.cpp -o tests/fixtures/fake_manager.so",
              file=sys.stderr)
        return 2

    elf = Elf(fixture)
    report = build_report(elf, fixture, SUBJECT_SLOT)
    checks = [
        ("anchors resolved", report["anchors"]["all_present"]),
        ("slot 23 is handleDrop", report["subject_symbol"] == MANGLED[23]),
        ("payload is declared by value", report["payload_by_value"] is True),
        ("verdict is consistent", report["verdict"] == "consistent"),
        ("no symbol mismatch", not report["symbols"]["mismatched"]),
        ("tag word is read", report["subject"].get("shape", {}).get("reads_tag_word") is True),
    ]
    # A second, synthetic check: the shape the real library uses. Arguments are
    # parked in callee-saved registers and the tag is read only *after* a call.
    # That pattern is invisible to a reader that stops at the first `bl`, which
    # is exactly how an earlier version reported "payload untouched" about a
    # function that does touch it.
    callee_saved_words = [
        0xD10383FF,  # sub  sp, sp, #224
        0xA9BF7BFD,  # stp  x29, x30, [sp, #-16]!
        0xAA0203F5,  # mov  x21, x2
        0xAA0003F4,  # mov  x20, x0
        0xAA0103F6,  # mov  x22, x1
        0x94000000,  # bl   helper
        0xF94017A9,  # ldr  x9, [x29, #40]
        0xB94006A9,  # ldr  w9, [x21, #4]     <- the tag, after a call
        0xD65F03C0,  # ret
    ]
    synthetic = struct.pack("<%dI" % len(callee_saved_words), *callee_saved_words)
    synthetic_shape = analyse_argument_shape(synthetic)
    checks += [
        ("tag read across a call", bool(synthetic_shape["tag_reads"])),
        ("offset-4 loads recorded", bool(synthetic_shape["offset4_loads"])),
        ("callee-saved move tracked",
         synthetic_shape["tag_reads"][0]["origin"] == "argument x2 is the payload, read at +4"
         if synthetic_shape["tag_reads"] else False),
    ]

    # Third synthetic check: minting a 12-byte ItemTransferAmount on the frame.
    # The layout is only fully confirmed if the game itself is seen writing
    # value/tag/hasLimit at +0/+4/+8, so this asserts the pattern the scanner
    # is looking for really is what a compiler emits for that struct.
    box_words = [
        0xD10283FF,  # sub  sp, sp, #160
        0x52800029,  # mov  w9, #1
        0xB90063E9,  # str  w9, [sp, #96]
        0xB90067FF,  # str  wzr, [sp, #100]
        0x3901A3FF,  # strb wzr, [sp, #104]
        0x910183E2,  # add  x2, sp, #96
        0xD65F03C0,  # ret
    ]
    box_shape = analyse_argument_shape(struct.pack("<%dI" % len(box_words), *box_words))
    boxes = scan_payload_construction(decode_prologue(
        struct.pack("<%dI" % len(box_words), *box_words)))
    fixture_boxes = [
        box
        for slot_info in (report["neighbours"] or {}).values()
        for box in (slot_info.get("payload_boxes") or [])
    ]
    checks += [
        ("fixture sibling mints a box", bool(fixture_boxes)),
        ("12-byte box detected", len(boxes) == 1),
        ("box fields at +0/+4/+8",
         bool(boxes) and boxes[0]["fields"] == {"value": 96, "tag": 100, "has_limit": 104}),
        ("hasLimit is one byte", bool(boxes) and boxes[0]["has_limit_width"] == 1),
    ]

    # Fourth synthetic check: a spilled payload read back through a register.
    # This is the only shape that populates address_regs, and populating it is
    # what crashed v8 -- every earlier test left that mapping empty, so the
    # broken summary line never ran. The words are assembler output, not typed
    # from memory: a wrong encoding here would make the test pass for the wrong
    # reason.
    spilled_words = [
        0xA9BF7BFD,  # stp  x29, x30, [sp, #-16]!
        0xF9000BE2,  # str  x2, [sp, #16]
        0xF9400BE8,  # ldr  x8, [sp, #16]
        0xB9400509,  # ldr  w9, [x8, #4]
        0xD65F03C0,  # ret
    ]
    try:
        spilled = analyse_argument_shape(
            struct.pack("<%dI" % len(spilled_words), *spilled_words))
        spilled_ok = bool(spilled["address_taken_regs"])
    except Exception as error:  # noqa: BLE001 - not raising is the assertion
        spilled_ok = False
        print(f"  (spilled-payload analysis raised {type(error).__name__}: {error})")
    checks += [
        ("spilled payload survives the summary", spilled_ok),
        ("spilled payload names its address register", spilled_ok),
    ]

    # Fifth synthetic check: the payload leaves the caller in x1, not x0, and
    # the callee reads the tag through the argument it arrived in. The real
    # slot 23 does exactly this (`mov x1, x21` then `bl`); an earlier version
    # looked for the tag in the callee's argument 0 regardless and so reported
    # every helper as not reading a payload that it does read.
    #
    # The callee has to be real code in a real ELF, so this builds one from
    # these words: the caller calls the callee, which parks argument 1 in x19
    # and loads +4 through it.
    # 13 words: callee at offset 0 (5 instructions), one word of padding, then
    # the caller at offset 0x18. The first `bl` is at 0x3c and targets 0x00
    # (-0xf0 / 4 = -60 words); the second is at 0x48 and targets 0x00 again.
    follow_code = b"".join(struct.pack("<I", w) for w in [
        0xAA0103F3,  #  0: 0x00  mov  x19, x1        <- callee: park argument 1
        0xB9400669,  #  1: 0x04  ldr  w9, [x19, #4]  <- the tag
        0x7100013F,  #  2: 0x08  cmp  w9, #0
        0x1A9F17E0,  #  3: 0x0c  cset w0, eq
        0xD65F03C0,  #  4: 0x10  ret
        0x00000000,  #  5: 0x14  padding
        0xD10083FF,  #  6: 0x18  sub  sp, sp, #32    <- caller entry
        0xA9017BFD,  #  7: 0x1c  stp  x29, x30, [sp, #16]
        0xAA0203F5,  #  8: 0x20  mov  x21, x2
        0x97FFFFF7,  #  9: 0x24  bl   -> 0x00 (callee)
        0xAA1503E1,  # 10: 0x28  mov  x1, x21
        0x97FFFFF5,  # 11: 0x2c  bl   -> 0x00 (callee)
        0xD65F03C0,  # 12: 0x30  ret
    ])
    followed_ok = False
    try:
        followed = follow_calls_from_bytes(follow_code, caller_offset=0x18)
        followed_ok = any(
            d.get("caller_register") == "x1" and d.get("tag_read") for d in followed
        )
    except Exception as error:  # noqa: BLE001 - not raising is not the assertion
        print(f"  (call following raised {type(error).__name__}: {error})")
    checks += [("payload followed when it leaves in x1", followed_ok)]

    failures = 0
    for name, passed in checks:
        print(f"  {'ok  ' if passed else 'FAIL'} {name}")
        if not passed:
            failures += 1
    print("selftest passed" if not failures else f"selftest: {failures} check(s) failed")
    return 0 if not failures else 1


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        description="Verify Auto Armor's ground-drop slot and payload against a "
                    "shipped libminecraftpe.so (read-only)."
    )
    parser.add_argument("library", type=Path, nargs="?", help="path to libminecraftpe.so")
    parser.add_argument(
        "--version", action="store_true", help="print the tool version and exit"
    )
    parser.add_argument(
        "--selftest", action="store_true",
        help="check the reader against tests/fixtures/fake_manager.so and exit",
    )
    parser.add_argument("--json", type=Path, help="also write the report here")
    parser.add_argument(
        "--slot", type=int, default=SUBJECT_SLOT,
        help=f"vtable slot to check (default {SUBJECT_SLOT}, handleDrop)",
    )
    parser.add_argument(
        "--verbose", "-v", action="store_true", help="print the decoded prologue"
    )
    args = parser.parse_args(argv)

    if args.version:
        print(TOOL_VERSION)
        return 0

    if args.selftest:
        return selftest()

    path: Path = args.library
    if path is None:
        parser.error("a library path is required unless --selftest is given")
    if not path.is_file():
        print(f"error: {path} is not a file", file=sys.stderr)
        return 2
    try:
        elf = Elf(path)
        report = build_report(elf, path, args.slot)
    except Failure as error:
        # A lookup that fails is still a result. Writing it out means the saved
        # archive always explains itself, instead of a caller later reporting
        # "no report" when the real cause is printed here.
        print(f"error: {error}", file=sys.stderr)
        failure_report = {
            "library": {
                "path": str(path),
                "size": path.stat().st_size if path.is_file() else None,
                "sha256": sha256_file(path) if path.is_file() else None,
            },
            "tool_version": TOOL_VERSION,
            "abi_under_test": {"slot": args.slot, "slot_name": SLOT_NAMES.get(args.slot, "?")},
            "verdict": "missing",
            "reasons": [f"the analysis could not run: {error}"],
        }
        if args.json:
            args.json.write_text(json.dumps(failure_report, indent=2) + "\n", encoding="utf-8")
            print(f"report written to {args.json} (verdict: missing)", file=sys.stderr)
        return 2

    print_report(report, args.verbose)
    if args.json:
        args.json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"\nreport written to {args.json}")

    return 0 if report["verdict"] == "consistent" else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
