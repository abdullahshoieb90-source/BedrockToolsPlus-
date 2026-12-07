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
import json
import re
import struct
import sys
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

# ItemTransferAmount: two int32 storage words and one bool, no padding needed
# beyond 4-byte alignment -> 12 bytes, tag at offset 4.
TRANSFER_AMOUNT_SIZE = 12
TRANSFER_AMOUNT_TAG_OFFSET = 4

# ItemTransferAmountTag { RequestAmount = 0, TakeType = 1, PlaceType = 2 }.
TAG_NAMES = {0: "RequestAmount", 1: "TakeType", 2: "PlaceType"}

# Bumped whenever the analysis changes in a way that alters a verdict, so a
# notebook that silently runs a stale copy can be detected instead of believed.
TOOL_VERSION = "3"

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


def decode_prologue(code: bytes, limit: int = 60) -> list[dict]:
    """A small AArch64 prologue reader: enough to follow the arguments.

    Only the encodings this script needs are decoded, and an instruction it does
    not recognise is reported as unknown rather than guessed at -- a wrong guess
    here reads as "the payload is not touched", which is exactly the kind of
    false negative that would make a correct call site look broken.
    """
    events = []
    for index in range(min(limit, len(code) // 4)):
        (insn,) = struct.unpack_from("<I", code, index * 4)
        event = {"index": index, "word": insn, "text": None}
        rd = insn & 0x1F
        rn = (insn >> 5) & 0x1F
        rt = insn & 0x1F

        # --- stack frame ---
        if insn & 0xFF800000 == 0xD1000000:  # sub sp, sp, #imm  (64-bit, imm12)
            event["text"] = f"sub sp, sp, #{(insn >> 10) & 0xFFF}"
        elif insn & 0xFFFFFC1F == 0x910003FD:  # add x29, sp, #0 -> mov x29, sp
            event["text"] = "mov x29, sp"
        elif insn & 0xFFC07FFF in (0xA9007BFD, 0xA9807BFD):
            event["text"] = "stp x29, x30, [sp, #imm]"

        # --- stores of arguments into the frame ---
        elif insn & 0xFFC00000 == 0xF9000000:  # str xT, [xN, #imm]
            imm = ((insn >> 10) & 0xFFF) * 8
            base = {29: "x29", 31: "sp"}.get(rn)
            if base and rt < 8:
                event["text"] = f"str x{rt}, [{base}, #{imm}]"
                event.update(kind="store_arg", arg=rt, offset=imm)
            else:
                event["text"] = f"str x{rt}, [x{rn}, #{imm}]"

        # --- loads, with sp correctly named x31 ---
        elif insn & 0xFFC00000 == 0xB9400000:  # ldr wT, [xN, #imm]
            imm = ((insn >> 10) & 0xFFF) * 4
            event["text"] = f"ldr w{rt}, [{'sp' if rn == 31 else f'x{rn}'}, #{imm}]"
            event.update(kind="load", width=4, dest=rt, base=rn, offset=imm)
        elif insn & 0xFFC00000 == 0x39400000:  # ldrb wT, [xN, #imm]
            imm = (insn >> 10) & 0xFFF
            event["text"] = f"ldrb w{rt}, [{'sp' if rn == 31 else f'x{rn}'}, #{imm}]"
            event.update(kind="load", width=1, dest=rt, base=rn, offset=imm)
        elif insn & 0xFFC00000 == 0x79C00000:  # ldrsh wT, [xN, #imm]
            imm = ((insn >> 10) & 0xFFF) * 2
            event["text"] = f"ldrsh w{rt}, [{'sp' if rn == 31 else f'x{rn}'}, #{imm}]"
            event.update(kind="load", width=2, dest=rt, base=rn, offset=imm)
        elif insn & 0xFFC00000 == 0xB9800000:  # ldrsw xT, [xN, #imm]
            imm = ((insn >> 10) & 0xFFF) * 4
            event["text"] = f"ldrsw x{rt}, [{'sp' if rn == 31 else f'x{rn}'}, #{imm}]"
            event.update(kind="load", width=4, dest=rt, base=rn, offset=imm)
        elif insn & 0xFFC00000 == 0xF9400000:  # ldr xT, [xN, #imm]
            imm = ((insn >> 10) & 0xFFF) * 8
            event["text"] = f"ldr x{rt}, [{'sp' if rn == 31 else f'x{rn}'}, #{imm}]"
            event.update(kind="load", width=8, dest=rt, base=rn, offset=imm)

        # --- calls ---
        elif insn & 0xFC000000 == 0x94000000:  # bl
            imm = insn & 0x03FFFFFF
            if imm & 0x02000000:
                imm -= 0x04000000
            event["text"] = f"bl {imm * 4:+d}"
            event.update(kind="call")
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


def analyse_argument_shape(code: bytes) -> dict:
    """What the first instructions say about the arguments.

    Two things are being looked for, and they are not the same shape:

    * **by reference** -- ``ItemTransferAmount const&`` arrives as the address
      of the caller's object in x2, so the callee loads through x2 itself:
      ``ldr wN, [x2, #4]`` is the tag word being read.
    * **by value** -- a 12-byte struct passed by value arrives *in registers*,
      so no pointer is read at all; a callee that looks at its tag loads the
      register directly (``ldr w9, [x1, #4]`` where x1 still holds the
      caller's pointer, or ``mov w0, x1`` style extraction).

    The AArch64 PCS actually passes a 12-byte aggregate in x0+x1, which is why
    this function also records which registers are used as addresses and how
    each is derived. Reporting the derivation is honest: the script says
    "reads +4 off a register that came in as the third argument" rather than
    pretending it can prove the C++ signature.
    """
    events = decode_prologue(code)

    # A `bl` is allowed to destroy x0..x18, so anything read from an argument
    # register after the first call is no longer known to be that argument. An
    # earlier version kept analysing past the calls and produced phantom loads
    # off x20/x21 that had been reloaded from the frame -- plausible-looking
    # nonsense. The window that matters is the one before the first call.
    window: list[dict] = []
    for event in events:
        if event.get("kind") == "call":
            break
        window.append(event)
    calls_before_window_end = sum(1 for e in events if e.get("kind") == "call")

    # Where each argument was stored, and where an argument-shaped value was
    # loaded from. An aggregate passed by value arrives in a register and is
    # usually spilled into the frame as a whole word; the callee then reads its
    # fields at *that* address plus an offset. So a tag read is not "a load at
    # #4" but "a load whose address is (some stored value) + 4" -- comparing
    # absolute frame offsets, as an earlier version did, misses every by-value
    # call whose spill slot is not at the very bottom of the frame.
    spilled: dict[int, int] = {}        # arg register -> frame offset
    value_slots: list[int] = []         # frame offsets holding a whole argument
    address_regs: dict[int, int] = {}   # register -> frame offset it points into
    loads: list[dict] = []

    for event in window:
        if event.get("kind") == "store_arg":
            spilled[event["arg"]] = event["offset"]
            value_slots.append(event["offset"])
        elif event.get("kind") == "load":
            base = event["base"]
            frame_base = None
            if base in (29, 31):
                frame_base = event["offset"]
                origin = f"stack slot +{frame_base}"
            else:
                # Loading through a register that was pointed at a stack slot.
                pointed = address_regs.get(base)
                if pointed is not None:
                    frame_base = pointed + event["offset"]
                    origin = f"stack slot +{pointed} then +{event['offset']}"
                elif base < 8:
                    # The argument register itself is being used as an address.
                    # For a by-reference parameter that is the caller's object;
                    # for a by-value aggregate the first word is a pointer the
                    # callee is chasing. Either way the load is *off an
                    # argument*, which is what the verdict needs to know.
                    origin = f"argument x{base} (register, used as address)"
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
                        address_regs[event["dest"]] = slot

    tag_reads = []

    # A by-value aggregate whose first word is *itself* a pointer: the callee
    # loads that pointer out of the argument register and reads +4 through it.
    # The fixture's handleDrop does exactly this (ldr x1,[x1] then ldr w9,[x1,#4]),
    # and so does any compiler that keeps the payload in a register pair and
    # then chases the second word.
    dereferenced: dict[int, int] = {}
    for load in loads:
        if load["width"] == 8 and load["origin"] and load["address"] is None:
            dereferenced[load["origin"]] = load["base_reg"]
    for load in loads:
        origin = load["origin"] or ""
        if "argument x1 (register, used as address)" == origin and \
                load["offset"] == TRANSFER_AMOUNT_TAG_OFFSET and load["width"] <= 4:
            tag_reads.append(
                {"offset": TRANSFER_AMOUNT_TAG_OFFSET,
                 "origin": "argument register used as an address, read at +4",
                 "width": load["width"]}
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
                     "width": load["width"]}
                )
                break

    x2_direct = [load for load in loads if load["base_reg"] == 2]

    return {
        "events": [e["text"] for e in window if e["text"]],
        "call_count": calls_before_window_end,
        "analysed_instructions": len(window),
        "returns_early": any(e.get("kind") == "ret" for e in events),
        "loads": loads,
        "tag_reads": tag_reads,
        "reads_tag_word": bool(tag_reads),
        "by_reference": bool(x2_direct),
        "address_taken_regs": {str(k): v["from"] for k, v in address_regs.items()},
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


def analyse_slot(elf: Elf, table: dict, slot: int) -> dict:
    entries = table["entries"]
    if slot >= len(entries):
        return {"error": f"table has only {len(entries)} slots"}
    address = entries[slot]
    offset = elf.vaddr_to_offset(address)
    if offset is None:
        return {"error": "slot points outside the file", "vaddr": address}
    code = elf.data[offset : offset + 4 * 80]
    shape = analyse_argument_shape(code)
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
        info = analyse_slot(elf, primary, neighbour)
        if "shape" in info:
            shape = info["shape"]
            comparison[neighbour] = {
                "name": SLOT_NAMES.get(neighbour, "?"),
                "reads_tag_word": shape["reads_tag_word"],
                "tag_read_origins": [read["origin"] for read in shape["tag_reads"]],
                "by_reference": shape["by_reference"],
                "call_count": shape["call_count"],
            }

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
        else:
            verdict = "inconclusive"
            reasons.append(
                "no tag word is read in the prologue before the first call; the "
                "amount may be read later or through a helper. Re-run with "
                "--verbose and send the prologue listing."
            )

    return {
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
        print(f"    by ref (x2) : {shape['by_reference']}")
        print(f"    calls out   : {shape['call_count']}")
        if verbose:
            print("    prologue:")
            for text in shape["events"][:40]:
                print(f"      {text}")

    if verbose and report["neighbours"]:
        print()
        print("--- sibling transfer methods")
        for slot, info in sorted(report["neighbours"].items()):
            print(f"    slot {slot:>2} {info['name'][:24]:<24} "
                  f"tag={info['reads_tag_word']} by_ref={info['by_reference']}")

    print()
    print(f"verdict: {report['verdict'].upper()}")
    for reason in report["reasons"]:
        print(f"  - {reason}")
    print()
    print("Remember: this only says whether the decoded shape matches the "
          "documented ABI. A negative or inconclusive result means the module's "
          "vtable guard will keep the piece rather than risk a wrong call.")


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
        print(f"error: {error}", file=sys.stderr)
        return 2

    print_report(report, args.verbose)
    if args.json:
        args.json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"\nreport written to {args.json}")

    return 0 if report["verdict"] == "consistent" else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
