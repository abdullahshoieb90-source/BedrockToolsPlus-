# Paste this entire file into ONE Google Colab code cell.
# It mounts Google Drive, checks the ARM64 ELF, searches the CapeRenderer
# byte signature from PR #310, and disassembles each match with Capstone.
#
# IMPORTANT:
#   1. Change SO_PATH below to the actual file location in your Drive.
#   2. A byte match is only a candidate, not proof that this is the cape renderer.
#   3. The printed ELF virtual address is not a runtime address (ASLR applies).

from google.colab import drive

drive.mount("/content/drive")

from pathlib import Path
import hashlib
import mmap
import struct
import subprocess
import sys

# Edit this if libminecraftpe.so is inside a subfolder in MyDrive.
SO_PATH = Path("/content/drive/MyDrive/libminecraftpe.so")

# Exact AArch64 pattern added from PR #310. It may only match the game build
# from which that pattern was extracted.
SIGNATURE_HEX = (
    "f4 4f 05 a9 28 00 40 f9 f3 03 01 aa 09 00 40 f9 "
    "f5 03 00 aa f4 03 02 aa 1f 01 09 eb c3 00 00 54"
)
PATTERN = bytes.fromhex(SIGNATURE_HEX)

if not SO_PATH.is_file():
    raise FileNotFoundError(
        f"File not found: {SO_PATH}\n"
        "Edit SO_PATH to the exact path under /content/drive/MyDrive/."
    )

file_size = SO_PATH.stat().st_size
if file_size == 0:
    raise ValueError(f"The file is empty: {SO_PATH}")

print(f"File: {SO_PATH}")
print(f"Size: {file_size:,} bytes ({file_size / (1024 ** 2):.1f} MiB)")
print("Calculating SHA-256...")
sha256 = hashlib.sha256()
with SO_PATH.open("rb") as file_obj:
    while True:
        chunk = file_obj.read(8 * 1024 * 1024)
        if not chunk:
            break
        sha256.update(chunk)
print(f"SHA-256: {sha256.hexdigest()}")

ELF_MAGIC = b"\x7fELF"
ELFCLASS64 = 2
ELFDATA2LSB = 1
ELFDATA2MSB = 2
EM_AARCH64 = 183
PT_LOAD = 1
PT_NOTE = 4
PF_X = 1

with SO_PATH.open("rb") as file_obj:
    with mmap.mmap(file_obj.fileno(), 0, access=mmap.ACCESS_READ) as image:
        if image[:4] != ELF_MAGIC:
            raise ValueError("This file does not have an ELF header.")
        if len(image) < 64:
            raise ValueError("The ELF file is too small to contain an ELF64 header.")

        ident = image[:16]
        if ident[4] != ELFCLASS64:
            raise ValueError(f"Expected ELF64, got ELF class {ident[4]}.")
        if ident[5] == ELFDATA2LSB:
            endian = "<"
            endian_name = "little-endian"
        elif ident[5] == ELFDATA2MSB:
            endian = ">"
            endian_name = "big-endian"
        else:
            raise ValueError(f"Unknown ELF byte order: {ident[5]}.")

        # ELF64 header: e_ident, e_type, e_machine, e_version, e_entry,
        # e_phoff, e_shoff, e_flags, e_ehsize, e_phentsize, e_phnum, ...
        elf_header = struct.unpack_from(endian + "16sHHIQQQIHHHHHH", image, 0)
        e_machine = elf_header[2]
        e_phoff = elf_header[5]
        e_phentsize = elf_header[9]
        e_phnum = elf_header[10]

        machine_name = {
            EM_AARCH64: "AArch64 / ARM64",
        }.get(e_machine, f"unknown machine ({e_machine})")
        print(f"ELF: 64-bit, {endian_name}, {machine_name}")
        if e_machine != EM_AARCH64 or endian != "<":
            print("WARNING: expected a little-endian ARM64 game library.")

        phdr_format = endian + "IIQQQQQQ"
        phdr_size = struct.calcsize(phdr_format)
        if e_phentsize < phdr_size:
            raise ValueError(
                f"Unexpected ELF program-header size: {e_phentsize} (< {phdr_size})."
            )
        if e_phoff + e_phnum * e_phentsize > len(image):
            raise ValueError("ELF program-header table extends past the end of the file.")

        load_segments = []
        note_segments = []
        for index in range(e_phnum):
            header_offset = e_phoff + index * e_phentsize
            p_type, p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, _p_align = (
                struct.unpack_from(phdr_format, image, header_offset)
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

        # Read the GNU build ID from PT_NOTE, if present.
        build_id = None
        for note_offset, note_size in note_segments:
            cursor = note_offset
            note_end = note_offset + note_size
            while cursor + 12 <= note_end:
                name_size, desc_size, note_type = struct.unpack_from(
                    endian + "III", image, cursor
                )
                name_start = cursor + 12
                name_end = name_start + name_size
                desc_start = (name_end + 3) & ~3
                desc_end = desc_start + desc_size
                if name_end > note_end or desc_end > note_end:
                    break
                name = image[name_start:name_end].rstrip(b"\0")
                if name == b"GNU" and note_type == 3:
                    build_id = image[desc_start:desc_end].hex()
                    break
                cursor = (desc_end + 3) & ~3
            if build_id:
                break
        print(f"GNU Build ID: {build_id or 'not present in PT_NOTE'}")

        # Search the whole ELF and report which matches are inside executable
        # PT_LOAD segments. Scanning the whole file also exposes suspicious
        # matches that occur only in non-executable data.
        hits = []
        search_from = 0
        while True:
            offset = image.find(PATTERN, search_from)
            if offset < 0:
                break
            segment = next(
                (
                    s
                    for s in load_segments
                    if s["offset"] <= offset < s["offset"] + s["filesz"]
                ),
                None,
            )
            if segment is not None:
                virtual_address = segment["vaddr"] + (offset - segment["offset"])
                executable = bool(segment["flags"] & PF_X)
            else:
                virtual_address = None
                executable = False
            hits.append((offset, virtual_address, executable, segment))
            search_from = offset + 1

        print(f"\nSignature: {SIGNATURE_HEX}")
        print(f"Exact byte matches in the ELF: {len(hits)}")
        if not hits:
            print(
                "No exact match. The signature may be for another game build, "
                "or this pattern may need to be re-derived."
            )
        else:
            for number, (offset, vaddr, executable, segment) in enumerate(hits, 1):
                print(f"\nMatch {number}:")
                print(f"  File offset: 0x{offset:x}")
                if vaddr is not None:
                    print(f"  ELF virtual address: 0x{vaddr:x} (not runtime address)")
                    print(f"  In executable PT_LOAD segment: {'yes' if executable else 'no'}")
                    print(f"  PT_LOAD segment index: {segment['index']}")
                else:
                    print("  In a mapped PT_LOAD segment: no")

            executable_hits = [hit for hit in hits if hit[2] and hit[1] is not None]
            if len(hits) != 1 or len(executable_hits) != 1:
                print(
                    "\nWARNING: do not hook based on this result yet. A strong candidate "
                    "should be a single match in an executable PT_LOAD segment, and "
                    "the disassembly still needs manual verification."
                )

            if executable_hits and e_machine == EM_AARCH64 and endian == "<":
                try:
                    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
                except ImportError:
                    print("\nInstalling Capstone for ARM64 disassembly...")
                    subprocess.check_call(
                        [sys.executable, "-m", "pip", "install", "-q", "capstone"]
                    )
                    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

                disassembler = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
                print("\nARM64 disassembly around executable match(es):")
                for number, (match_offset, match_vaddr, _is_executable, segment) in enumerate(
                    executable_hits, 1
                ):
                    segment_offset = segment["offset"]
                    segment_end = segment_offset + segment["filesz"]
                    # Show 16 instructions before and up to 24 after the match.
                    window_start = max(segment_offset, match_offset - 16 * 4)
                    window_start = segment_offset + ((window_start - segment_offset) // 4) * 4
                    window_end = min(
                        segment_end,
                        match_offset + len(PATTERN) + 24 * 4,
                    )
                    window_end = segment_offset + ((window_end - segment_offset) // 4) * 4
                    if window_end <= window_start:
                        print(f"  Match {number}: no aligned instruction window available.")
                        continue
                    code = image[window_start:window_end]
                    start_vaddr = segment["vaddr"] + (window_start - segment_offset)
                    print(f"\n  Match {number} (match starts at 0x{match_vaddr:x}):")
                    for instruction in disassembler.disasm(code, start_vaddr):
                        marker = (
                            ">>"
                            if match_vaddr <= instruction.address < match_vaddr + len(PATTERN)
                            else "  "
                        )
                        raw_bytes = instruction.bytes.hex(" ")
                        print(
                            f"  {marker} 0x{instruction.address:016x}: "
                            f"{raw_bytes:<32} {instruction.mnemonic:<8} {instruction.op_str}"
                        )

print(
    "\nReminder: an exact, unique byte match is not enough to prove the function's "
    "identity or ABI. Confirm the surrounding disassembly against the intended "
    "Minecraft build before installing a hook."
)
