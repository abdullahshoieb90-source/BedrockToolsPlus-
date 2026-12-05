# Paste this entire file into a Google Colab code cell.
# It checks the signature and hard-coded RVAs used by PhysicsCapeModule on main
# against the libminecraftpe.so mounted from Google Drive.
#
# It does NOT prove the functions' meaning or ABI; review the disassembly before
# enabling the hook. Addresses printed below are ELF virtual addresses (RVAs),
# not runtime addresses with the Android load bias applied.

from google.colab import drive

drive.mount("/content/drive")

from pathlib import Path
import hashlib
import mmap
import struct
import subprocess
import sys

SO_PATH = Path("/content/drive/MyDrive/libminecraftpe.so")

# Exact pattern from main:src/modules/visual/physicscape.cpp
PHYSICS_CAPE_PATTERN = bytes.fromhex(
    "FF 83 01 D1 EB 2B 01 6D E9 23 02 6D FD 7B 03 A9 F6 57 04 A9 F4 4F 05 A9"
)

# RVAs used by PhysicsCapeModule on main.
TARGET_RVAS = {
    "GetInterpolatedPosFn hard-coded RVA": 0xFDAB7EC,
    "Cape hook fallback RVA": 0xFFDEDB0,
}

if not SO_PATH.is_file():
    raise FileNotFoundError(
        f"File not found: {SO_PATH}\n"
        "Edit SO_PATH to the exact path under /content/drive/MyDrive/."
    )

print(f"Library: {SO_PATH}")
print(f"Size: {SO_PATH.stat().st_size:,} bytes")
print("Calculating SHA-256...")
sha256 = hashlib.sha256()
with SO_PATH.open("rb") as file_obj:
    while True:
        chunk = file_obj.read(8 * 1024 * 1024)
        if not chunk:
            break
        sha256.update(chunk)
print(f"SHA-256: {sha256.hexdigest()}")

try:
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
except ImportError:
    print("Installing Capstone...")
    subprocess.check_call([sys.executable, "-m", "pip", "install", "-q", "capstone"])
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

ELF_MAGIC = b"\x7fELF"
ELFCLASS64 = 2
ELFDATA2LSB = 1
EM_AARCH64 = 183
ET_DYN = 3
PT_LOAD = 1
PT_NOTE = 4
PF_X = 1


def align4(value):
    return (value + 3) & ~3


def find_all(image, needle, start, end):
    found = []
    pos = image.find(needle, start, end)
    while pos >= 0:
        found.append(pos)
        pos = image.find(needle, pos + 1, end)
    return found


def print_disassembly(image, segment, center_va, before=0x30, after=0xA0, md=None):
    """Disassemble a bounded VA window around an address within one PT_LOAD."""
    seg_va_start = segment["vaddr"]
    seg_va_end = seg_va_start + segment["filesz"]
    va_start = max(seg_va_start, center_va - before)
    va_end = min(seg_va_end, center_va + after)
    # Align the start to an AArch64 instruction boundary relative to the segment.
    va_start = seg_va_start + ((va_start - seg_va_start) // 4) * 4
    va_end = seg_va_start + ((va_end - seg_va_start) // 4) * 4
    if va_end <= va_start:
        print("  No aligned instruction window available.")
        return

    file_start = segment["offset"] + (va_start - seg_va_start)
    file_end = segment["offset"] + (va_end - seg_va_start)
    code = image[file_start:file_end]
    for instruction in md.disasm(code, va_start):
        marker = ">>" if instruction.address == center_va else "  "
        print(
            f"  {marker} 0x{instruction.address:016x}: "
            f"{instruction.bytes.hex(' '):<32} "
            f"{instruction.mnemonic:<8} {instruction.op_str}"
        )


def scan_direct_bl_xrefs(image, exec_segments, target_vas):
    """Find direct AArch64 BL imm26 instructions targeting the given ELF VAs."""
    refs = []
    for segment in exec_segments:
        seg_start = segment["offset"]
        seg_end = seg_start + segment["filesz"]
        # Align by the mapped VA; AArch64 instructions are 4 bytes.
        first_offset = seg_start + ((-segment["vaddr"]) % 4)
        for offset in range(first_offset, seg_end - 3, 4):
            word = int.from_bytes(image[offset:offset + 4], "little")
            if (word & 0xFC000000) != 0x94000000:  # BL with signed imm26
                continue
            immediate = word & 0x03FFFFFF
            if immediate & (1 << 25):
                immediate -= 1 << 26
            call_site_va = segment["vaddr"] + offset - seg_start
            destination_va = call_site_va + (immediate << 2)
            if destination_va in target_vas:
                refs.append((offset, call_site_va, destination_va, segment))
    return refs


with SO_PATH.open("rb") as file_obj:
    with mmap.mmap(file_obj.fileno(), 0, access=mmap.ACCESS_READ) as image:
        if len(image) < 64 or image[:4] != ELF_MAGIC:
            raise ValueError("The selected file is not a valid ELF64 library.")
        ident = image[:16]
        if ident[4] != ELFCLASS64 or ident[5] != ELFDATA2LSB:
            raise ValueError("Expected a 64-bit little-endian ELF file.")

        header = struct.unpack_from("<16sHHIQQQIHHHHHH", image, 0)
        e_type = header[1]
        e_machine = header[2]
        e_phoff = header[5]
        e_shoff = header[6]
        e_phentsize = header[9]
        e_phnum = header[10]
        e_shentsize = header[11]
        e_shnum = header[12]

        if e_machine != EM_AARCH64:
            raise ValueError(f"Expected AArch64 (machine 183); found {e_machine}.")
        print(f"ELF type: {'ET_DYN shared object' if e_type == ET_DYN else e_type}")
        if e_type != ET_DYN:
            print("WARNING: these source offsets may assume an ET_DYN load bias.")

        phdr_format = "<IIQQQQQQ"
        phdr_size = struct.calcsize(phdr_format)
        if e_phentsize < phdr_size or e_phoff + e_phnum * e_phentsize > len(image):
            raise ValueError("ELF program-header table is invalid or truncated.")

        load_segments = []
        note_segments = []
        for index in range(e_phnum):
            offset = e_phoff + index * e_phentsize
            p_type, p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, _p_align = (
                struct.unpack_from(phdr_format, image, offset)
            )
            if p_offset + p_filesz > len(image):
                continue
            if p_type == PT_LOAD:
                load_segments.append(
                    {
                        "index": index,
                        "offset": p_offset,
                        "vaddr": p_vaddr,
                        "filesz": p_filesz,
                        "flags": p_flags,
                    }
                )
            elif p_type == PT_NOTE:
                note_segments.append((p_offset, p_filesz))

        exec_segments = [segment for segment in load_segments if segment["flags"] & PF_X]

        # Print the GNU build ID when the ELF has a PT_NOTE segment.
        build_id = None
        for note_offset, note_size in note_segments:
            cursor = note_offset
            note_end = note_offset + note_size
            while cursor + 12 <= note_end:
                namesz, descsz, note_type = struct.unpack_from("<III", image, cursor)
                name_start = cursor + 12
                name_end = name_start + namesz
                desc_start = align4(name_end)
                desc_end = desc_start + descsz
                if name_end > note_end or desc_end > note_end:
                    break
                name = image[name_start:name_end].rstrip(b"\0")
                if name == b"GNU" and note_type == 3:
                    build_id = image[desc_start:desc_end].hex()
                    break
                cursor = align4(desc_end)
            if build_id:
                break
        print(f"GNU Build ID: {build_id or 'not present in PT_NOTE'}")

        # Search the main-branch module's own signature, not the earlier
        # CapeRenderer pattern that was found at 0x6dd7bcc.
        signature_matches = []
        for segment in exec_segments:
            start = segment["offset"]
            end = start + segment["filesz"]
            for offset in find_all(image, PHYSICS_CAPE_PATTERN, start, end):
                if offset + len(PHYSICS_CAPE_PATTERN) <= end:
                    va = segment["vaddr"] + offset - start
                    signature_matches.append((offset, va, segment))

        print("\nPhysicsCapeModule signature:")
        print("  " + PHYSICS_CAPE_PATTERN.hex(" ").upper())
        print(f"  Executable-segment matches: {len(signature_matches)}")
        for number, (offset, va, segment) in enumerate(signature_matches, 1):
            print(
                f"  Match {number}: file offset 0x{offset:x}, ELF VA 0x{va:x}, "
                f"PT_LOAD segment {segment['index']}"
            )

        md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
        for number, (_offset, va, segment) in enumerate(signature_matches, 1):
            print(f"\n  Disassembly around signature match {number} (0x{va:x}):")
            print_disassembly(
                image, segment, va, before=0x30, after=len(PHYSICS_CAPE_PATTERN) + 0xA0, md=md
            )
        checked_targets = []
        for label, rva in TARGET_RVAS.items():
            segment = next(
                (
                    item
                    for item in load_segments
                    if item["vaddr"] <= rva < item["vaddr"] + item["filesz"]
                ),
                None,
            )
            print(f"\n{label}: 0x{rva:x}")
            if segment is None:
                print("  Not mapped to file-backed PT_LOAD bytes; do not use as an RVA yet.")
                continue
            executable = bool(segment["flags"] & PF_X)
            print(f"  File offset: 0x{segment['offset'] + rva - segment['vaddr']:x}")
            print(f"  PT_LOAD segment: {segment['index']}")
            print(f"  Executable: {'yes' if executable else 'NO'}")
            print("  Disassembly around the target:")
            print_disassembly(image, segment, rva, before=0x30, after=0xA0, md=md)
            if executable:
                checked_targets.append(rva)

        # Compare the resolved pattern address with the raw hook fallback RVA.
        if len(signature_matches) == 1:
            match_va = signature_matches[0][1]
            fallback_rva = TARGET_RVAS["Cape hook fallback RVA"]
            print("\nResolved signature vs fallback:")
            print(f"  Signature match ELF VA: 0x{match_va:x}")
            print(f"  Fallback ELF RVA:       0x{fallback_rva:x}")
            print(f"  Same address:            {'YES' if match_va == fallback_rva else 'NO'}")
            checked_targets.append(match_va)

        checked_targets = sorted(set(checked_targets))
        if checked_targets:
            refs = scan_direct_bl_xrefs(image, exec_segments, set(checked_targets))
            print("\nDirect BL references to checked executable targets:")
            if not refs:
                print("  None found. Calls may be indirect (BLR/vtable); absence is not proof.")
            else:
                for index, (_offset, call_va, destination_va, _segment) in enumerate(refs[:60], 1):
                    print(f"  {index}. 0x{call_va:x} -> 0x{destination_va:x}")
                if len(refs) > 60:
                    print(f"  ... {len(refs) - 60} additional direct references omitted.")

print(
    "\nImportant: a mapped address and matching prologue do not establish the C++ "
    "function signature or renderParams layout. Verify the call sites/ABI before hooking."
)
