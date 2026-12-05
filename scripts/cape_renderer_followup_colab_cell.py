# Paste this entire file into a NEW Google Colab code cell after the first scan.
# It re-finds the signature, checks the function prologue seen in your output,
# disassembles a 0x400-byte code window, and searches ARM64 direct BL callers.
#
# The 0x400-byte window is an inspection window, not a guaranteed function size:
# stripped ELF files often have no local symbol names/sizes.

from google.colab import drive

drive.mount("/content/drive")

from pathlib import Path
import mmap
import struct
import subprocess
import sys

# Update this if the library is in a subfolder in MyDrive.
SO_PATH = Path("/content/drive/MyDrive/libminecraftpe.so")
SIGNATURE = bytes.fromhex(
    "f4 4f 05 a9 28 00 40 f9 f3 03 01 aa 09 00 40 f9 "
    "f5 03 00 aa f4 03 02 aa 1f 01 09 eb c3 00 00 54"
)
# These 16 bytes appeared immediately before the signature in the first scan.
# They are checked against the binary; do not assume this entry offset on another build.
EXPECTED_PRELUDE = bytes.fromhex(
    "ff 83 01 d1 fe 67 02 a9 f8 5f 03 a9 f6 57 04 a9"
)
DISASSEMBLY_WINDOW = 0x400

if not SO_PATH.is_file():
    raise FileNotFoundError(
        f"File not found: {SO_PATH}\n"
        "Edit SO_PATH to the exact path under /content/drive/MyDrive/."
    )

# Capstone is only used to decode the candidate instructions.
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
PT_LOAD = 1
PF_X = 1

with SO_PATH.open("rb") as file_obj:
    if SO_PATH.stat().st_size == 0:
        raise ValueError("The ELF file is empty.")
    with mmap.mmap(file_obj.fileno(), 0, access=mmap.ACCESS_READ) as image:
        if image[:4] != ELF_MAGIC or len(image) < 64:
            raise ValueError("The selected file is not a valid ELF64 library.")
        ident = image[:16]
        if ident[4] != ELFCLASS64 or ident[5] != ELFDATA2LSB:
            raise ValueError("Expected a 64-bit little-endian ELF file.")

        # ELF64 header fields.
        header = struct.unpack_from("<16sHHIQQQIHHHHHH", image, 0)
        e_machine = header[2]
        e_phoff = header[5]
        e_phentsize = header[9]
        e_phnum = header[10]
        if e_machine != EM_AARCH64:
            raise ValueError(f"Expected AArch64 (machine 183); found {e_machine}.")

        phdr_format = "<IIQQQQQQ"
        phdr_size = struct.calcsize(phdr_format)
        if e_phentsize < phdr_size or e_phoff + e_phnum * e_phentsize > len(image):
            raise ValueError("ELF program-header table is invalid or truncated.")

        exec_segments = []
        for index in range(e_phnum):
            phdr_offset = e_phoff + index * e_phentsize
            p_type, p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, _p_align = (
                struct.unpack_from(phdr_format, image, phdr_offset)
            )
            if (
                p_type == PT_LOAD
                and (p_flags & PF_X)
                and p_offset + p_filesz <= len(image)
            ):
                exec_segments.append(
                    {
                        "index": index,
                        "offset": p_offset,
                        "vaddr": p_vaddr,
                        "filesz": p_filesz,
                    }
                )

        # Search executable PT_LOAD segments only, and report every exact match.
        matches = []
        for segment in exec_segments:
            start = segment["offset"]
            end = start + segment["filesz"]
            position = image.find(SIGNATURE, start, end)
            while position >= 0:
                if position + len(SIGNATURE) <= end:
                    virtual_address = segment["vaddr"] + position - start
                    matches.append((position, virtual_address, segment))
                position = image.find(SIGNATURE, position + 1, end)

        print(f"Library: {SO_PATH}")
        print(f"Executable-segment signature matches: {len(matches)}")
        if not matches:
            raise RuntimeError(
                "The signature was not found in an executable segment. "
                "Do not use a hook target from this signature."
            )
        if len(matches) != 1:
            for index, (offset, virtual_address, segment) in enumerate(matches, 1):
                print(
                    f"  Match {index}: file offset 0x{offset:x}, "
                    f"ELF VA 0x{virtual_address:x}, segment {segment['index']}"
                )
            raise RuntimeError(
                "The signature is ambiguous in this library. Do not choose a match by guess."
            )

        match_offset, match_va, match_segment = matches[0]
        print(f"Pattern address: file offset 0x{match_offset:x}, ELF VA 0x{match_va:x}")
        print(f"Executable PT_LOAD segment: {match_segment['index']}")

        prelude_offset = match_offset - len(EXPECTED_PRELUDE)
        prologue_verified = (
            prelude_offset >= match_segment["offset"]
            and image[prelude_offset:match_offset] == EXPECTED_PRELUDE
        )
        if prologue_verified:
            entry_offset = prelude_offset
            entry_va = match_segment["vaddr"] + entry_offset - match_segment["offset"]
            print(f"Expected prologue found: probable function entry at 0x{entry_va:x}")
            print("  This is 0x10 bytes before the signature match.")
        else:
            entry_offset = match_offset
            entry_va = match_va
            print(
                "Expected 16-byte prologue was not found before the match. "
                "Function entry is unknown; disassembly below begins at the match."
            )

        # Disassemble a bounded window from the probable entry. The window may
        # include neighboring code if the routine is shorter than 0x400 bytes.
        segment_end = match_segment["offset"] + match_segment["filesz"]
        code_end = min(segment_end, entry_offset + DISASSEMBLY_WINDOW)
        code = image[entry_offset:code_end]
        code_va = match_segment["vaddr"] + entry_offset - match_segment["offset"]
        disassembler = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
        print(f"\nDisassembly window: [0x{code_va:x}, 0x{code_va + len(code):x})")
        print("  (The signature's instructions are marked with >>.)\n")
        function_bl_targets = []
        function_returns = []
        for instruction in disassembler.disasm(code, code_va):
            marker = (
                ">>"
                if match_va <= instruction.address < match_va + len(SIGNATURE)
                else "  "
            )
            raw_bytes = instruction.bytes.hex(" ")
            print(
                f"{marker} 0x{instruction.address:016x}: "
                f"{raw_bytes:<32} {instruction.mnemonic:<8} {instruction.op_str}"
            )
            if instruction.mnemonic == "bl":
                function_bl_targets.append((instruction.address, instruction.op_str))
            if instruction.mnemonic == "ret":
                function_returns.append(instruction.address)

        print(f"\nDirect BL instructions in the window: {len(function_bl_targets)}")
        for call_address, target_text in function_bl_targets:
            print(f"  BL at 0x{call_address:x} -> {target_text}")
        print("RET instructions in the window:")
        if function_returns:
            for ret_address in function_returns:
                print(f"  0x{ret_address:x}")
        else:
            print("  none in this window")

        # Scan AArch64 executable segments for direct BL instructions whose
        # calculated destination is either the probable entry or the pattern.
        # Indirect BLR/vtable calls are not discoverable by this simple scan.
        target_addresses = {match_va, entry_va}
        direct_xrefs = []
        for segment in exec_segments:
            seg_start = segment["offset"]
            seg_end = seg_start + segment["filesz"]
            # Align the first instruction by its mapped virtual address.
            first_offset = seg_start + ((-segment["vaddr"]) % 4)
            for offset in range(first_offset, seg_end - 3, 4):
                instruction_word = int.from_bytes(image[offset : offset + 4], "little")
                if (instruction_word & 0xFC000000) != 0x94000000:  # AArch64 BL imm26
                    continue
                immediate = instruction_word & 0x03FFFFFF
                if immediate & (1 << 25):
                    immediate -= 1 << 26
                call_site_va = segment["vaddr"] + offset - seg_start
                destination_va = call_site_va + (immediate << 2)
                if destination_va in target_addresses:
                    direct_xrefs.append(
                        (offset, call_site_va, destination_va, segment)
                    )

        print("\nDirect BL references to the probable entry / match:")
        if not direct_xrefs:
            print(
                "  None found. Calls may be indirect (BLR/vtable), or the candidate "
                "may not be called directly; absence is not proof."
            )
        else:
            print(f"  Found {len(direct_xrefs)} direct BL reference(s).")
            for index, (offset, call_va, destination_va, segment) in enumerate(
                direct_xrefs[:40], 1
            ):
                label = "entry" if destination_va == entry_va else "pattern address"
                print(
                    f"  {index}. call site ELF VA 0x{call_va:x} -> "
                    f"0x{destination_va:x} ({label})"
                )
                # Show a small caller instruction context around the BL.
                caller_start = max(segment["offset"], offset - 8)
                caller_start = segment["offset"] + (
                    (caller_start - segment["offset"]) // 4
                ) * 4
                caller_end = min(segment["offset"] + segment["filesz"], offset + 12)
                caller_end = segment["offset"] + (
                    (caller_end - segment["offset"]) // 4
                ) * 4
                caller_bytes = image[caller_start:caller_end]
                caller_va = segment["vaddr"] + caller_start - segment["offset"]
                for caller_instruction in disassembler.disasm(caller_bytes, caller_va):
                    mark = ">>" if caller_instruction.address == call_va else "  "
                    print(
                        f"     {mark} 0x{caller_instruction.address:016x}: "
                        f"{caller_instruction.bytes.hex(' '):<32} "
                        f"{caller_instruction.mnemonic:<8} {caller_instruction.op_str}"
                    )
            if len(direct_xrefs) > 40:
                print(f"  ... {len(direct_xrefs) - 40} more direct references omitted.")

print(
    "\nInterpretation: a unique match and direct callers still do not prove this is "
    "the cape renderer. Verify the complete function and call sites in a disassembler "
    "before writing a rendering hook."
)
