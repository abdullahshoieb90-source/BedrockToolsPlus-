"""
Phase 2: Targeted Cape Rendering Analysis for libminecraftpe.so (1.26.66)
==========================================================================

We know the string locations from Phase 1:
  CapeImageData     @ 0x0277ddc6
  CapeImageHeight   @ 0x0264407f
  CapeImageWidth    @ 0x0268301f
  CapeFlapAmountQuery @ 0x024aa28f

Now we:
1. Find code that REFERENCES these strings (ADRP + ADD pairs)
2. Find code accessing mCapeImage (offset 0xA8) / mCapeId (offset 0x150)
3. Identify candidate cape render functions
4. Extract byte signatures for Signatures.cpp
"""

from pathlib import Path
import struct
import re
import sys

LIB_PATH = Path("/content/drive/MyDrive/libminecraftpe.so")
OUTPUT_PATH = Path("/content/cape_signatures_phase2.txt")

# Known offsets from Skin.hpp
OFFSET_MCAPEIMAGE = 168   # 0xA8
OFFSET_MCAPEID    = 336   # 0x150

def read_u32(data, off):
    return struct.unpack_from("<I", data, off)[0]

def read_u64(data, off):
    return struct.unpack_from("<Q", data, off)[0]

def read_i32(data, off):
    return struct.unpack_from("<i", data, off)[0]

def find_all(data, pattern):
    offs = []
    start = 0
    while True:
        idx = data.find(pattern, start)
        if idx == -1: break
        offs.append(idx)
        start = idx + 1
    return offs

def hex16(data, off):
    return " ".join(f"{b:02x}" for b in data[off:off+16])

def hex32(data, off):
    return " ".join(f"{b:02x}" for b in data[off:off+32])

def adrp_add_target(data, insn_off, max_scan=64):
    """
    Given an ADRP instruction at insn_off, scan forward for an ADD that uses
    the same destination register, and compute the target address.
    Returns (target_addr, add_insn_off) or (None, None).
    """
    adrp_insn = read_u32(data, insn_off)
    # ADRP: op = 0b10010000, immhi = bits[23:5], immlo = bits[30:29], Rd = bits[4:0]
    if (adrp_insn & 0x9F000000) != 0x90000000:
        return None, None
    rd = adrp_insn & 0x1F
    immhi = (adrp_insn >> 5) & 0x7FFFF
    immlo = (adrp_insn >> 29) & 3
    page = (insn_off & ~0xFFF) + ((immhi << 12) | (immlo << 0))
    # Sign-extend immhi (it's actually a signed value shifted by 12)
    # immhi is 19 bits, bit 18 is sign
    if immhi & 0x40000:
        immhi_signed = immhi - 0x80000
    else:
        immhi_signed = immhi
    page = (insn_off & ~0xFFF) + (immhi_signed << 12)

    # Scan forward for ADD (or LDR with same Rd)
    for i in range(insn_off + 4, min(insn_off + max_scan, len(data) - 4), 4):
        add_insn = read_u32(data, i)
        # ADD (immediate): 0b10010001xxxxxxxxxxxxxxxxxxxxxxxxxxx
        if (add_insn & 0x9F000000) == 0x91000000:
            add_rd = add_insn & 0x1F
            add_rn = (add_insn >> 5) & 0x1F
            if add_rd == rd and add_rn == rd:
                imm12 = (add_insn >> 10) & 0xFFF
                shift = (add_insn >> 22) & 3  # 0 = LSL 0, 1 = LSL 12
                if shift == 1:
                    imm12 <<= 12
                return page + imm12, i
        # Also stop if we see a branch or return
        if (add_insn & 0x1F000000) == 0x14000000:  # B
            break
        if (add_insn & 0xFFFFFFFF) == 0xD65F0000:  # RET
            break
    return None, None

def find_references_to_string(data, string_off, max_distance=0x200000):
    """
    Find all ADRP+ADD pairs that point to the string at string_off.
    """
    string_page = string_off & ~0xFFF
    string_page_off = string_off & 0xFFF
    refs = []
    scan_end = min(len(data) - 4, len(data))
    for i in range(0, scan_end, 4):
        insn = read_u32(data, i)
        if (insn & 0x9F000000) != 0x90000000:
            continue
        rd = insn & 0x1F
        immhi = (insn >> 5) & 0x7FFFF
        immlo = (insn >> 29) & 3
        if immhi & 0x40000:
            immhi_signed = immhi - 0x80000
        else:
            immhi_signed = immhi
        page = (i & ~0xFFF) + (immhi_signed << 12)
        if abs(page - string_page) > max_distance:
            continue
        # Found ADRP to same page - now look for ADD
        target, add_off = adrp_add_target(data, i)
        if target is not None and target == string_off:
            refs.append((i, target))
    return refs

def find_ldr_with_offset(data, base_reg, offset, max_scan=256):
    """
    Find LDR instructions that access [base_reg, #offset].
    LDR (literal): 0b10010000xxxxxxxxxxxxxxxxxxxxxxxxxxx (offset page)
    LDR (register offset): 0b11111000xxxxxxxxxxxxxxxxxxxxxxxxxxx
    LDR (unsigned offset): 0b11111001xxxxxxxxxxxxxxxxxxxxxxxxxxx (32-bit)
    LDR (unsigned offset, 64-bit): 0b11111001xxxxxxxxxxxxxxxxxxxxxxxxxxx
    
    This is complex; we'll do a simpler heuristic scan.
    """
    results = []
    for i in range(0, len(data) - 4, 4):
        insn = read_u32(data, i)
        # LDR (unsigned immediate, 64-bit): op=11111001, size=10
        if (insn & 0xFFC00000) == 0xF8400000:
            rt = insn & 0x1F
            rn = (insn >> 5) & 0x1F
            imm9 = (insn >> 12) & 0x1FF
            imm = imm9 * 8  # 64-bit offset scaled by 8
            if imm == offset:
                results.append((i, rt, rn, imm))
        # LDR (unsigned immediate, 32-bit): op=11111001, size=01
        if (insn & 0xFFC00000) == 0xF8000000:
            rt = insn & 0x1F
            rn = (insn >> 5) & 0x1F
            imm9 = (insn >> 12) & 0x1FF
            imm = imm9 * 4  # 32-bit offset scaled by 4
            if imm == offset:
                results.append((i, rt, rn, imm))
    return results

def extract_signature(data, off, before=8, after=16):
    """Extract a byte signature around an offset."""
    start = max(0, off - before)
    end = min(len(data), off + after)
    chunk = data[start:end]
    sig = []
    for b in chunk:
        sig.append(f"{b:02x}")
    # Convert to signature format with ?? for variable bytes if needed
    return " ".join(sig), start, end

def main():
    data = LIB_PATH.read_bytes()
    print(f"Loaded {len(data):,} bytes from {LIB_PATH}\n")

    # Strings we care about
    strings = {
        "CapeImageData": 0x0277ddc6,
        "CapeImageHeight": 0x0264407f,
        "CapeImageWidth": 0x0268301f,
        "CapeFlapAmountQuery": 0x024aa28f,
    }

    results = {}

    with open(OUTPUT_PATH, "w") as f:
        f.write("=== Phase 2: Cape Rendering Analysis ===\n\n")

        for name, str_off in strings.items():
            print(f"\n{'='*70}")
            print(f"ANALYZING: {name} @ 0x{str_off:08x}")
            print(f"{'='*70}")
            f.write(f"\n{'='*70}\n")
            f.write(f"ANALYZING: {name} @ 0x{str_off:08x}\n")
            f.write(f"{'='*70}\n")

            # Show context around string
            print(f"\nString context: {hex32(data, str_off - 16)}")
            print(f"String: {data[str_off:str_off+32]}\n")
            f.write(f"\nString context: {hex32(data, str_off - 16)}\n")

            # Find ADRP+ADD references to this string
            refs = find_references_to_string(data, str_off)
            print(f"Found {len(refs)} ADRP+ADD references to this string")
            f.write(f"Found {len(refs)} ADRP+ADD references\n")

            for ref_off, target in refs:
                sig, s, e = extract_signature(data, ref_off, before=4, after=20)
                print(f"  Ref at 0x{ref_off:08x} -> 0x{target:08x}: {sig}")
                f.write(f"  Ref at 0x{ref_off:08x} -> 0x{target:08x}: {sig}\n")

            results[name] = refs

        # Search for mCapeImage (0xA8) and mCapeId (0x150) access
        print(f"\n{'='*70}")
        print("SEARCHING FOR mCapeImage (0xA8) AND mCapeId (0x150) ACCESS")
        print(f"{'='*70}")
        f.write(f"\n{'='*70}\n")
        f.write("SEARCHING FOR mCapeImage (0xA8) AND mCapeId (0x150) ACCESS\n")
        f.write(f"{'='*70}\n")

        for offset_name, offset in [("mCapeImage(0xA8)", OFFSET_MCAPEIMAGE), ("mCapeId(0x150)", OFFSET_MCAPEID)]:
            print(f"\nSearching for {offset_name} access...")
            f.write(f"\nSearching for {offset_name} access...\n")

            # LDR with immediate offset (scaled by 8 for 64-bit, 4 for 32-bit)
            ldr_64_target = offset
            ldr_32_target = offset

            matches = []
            for i in range(0, len(data) - 4, 4):
                insn = read_u32(data, i)
                # LDR 64-bit unsigned immediate
                if (insn & 0xFFC00000) == 0xF8400000:
                    imm9 = (insn >> 12) & 0x1FF
                    imm = imm9 * 8
                    if imm == ldr_64_target:
                        matches.append((i, "LDR 64-bit", imm))
                # LDR 32-bit unsigned immediate
                if (insn & 0xFFC00000) == 0xF8000000:
                    imm9 = (insn >> 12) & 0x1FF
                    imm = imm9 * 4
                    if imm == ldr_32_target:
                        matches.append((i, "LDR 32-bit", imm))

            print(f"  Found {len(matches)} direct LDR accesses to {offset_name}")
            f.write(f"  Found {len(matches)} direct LDR accesses to {offset_name}\n")

            for i, instr_type, imm in matches[:20]:
                sig, s, e = extract_signature(data, i, before=4, after=12)
                print(f"    0x{i:08x}: {instr_type} #{imm}  {sig}")
                f.write(f"    0x{i:08x}: {instr_type} #{imm}  {sig}\n")

        # Search for CapeFlapAmountQuery references (animation related)
        print(f"\n{'='*70}")
        print("CAPE FLAP AMOUNT QUERY - ANIMATION")
        print(f"{'='*70}")
        f.write(f"\n{'='*70}\n")
        f.write("CAPE FLAP AMOUNT QUERY - ANIMATION\n")
        f.write(f"{'='*70}\n")

        flap_refs = find_references_to_string(data, strings["CapeFlapAmountQuery"])
        print(f"Found {len(flap_refs)} references to CapeFlapAmountQuery")
        f.write(f"Found {len(flap_refs)} references to CapeFlapAmountQuery\n")
        for ref_off, target in flap_refs:
            sig, s, e = extract_signature(data, ref_off, before=4, after=20)
            print(f"  0x{ref_off:08x} -> 0x{target:08x}: {sig}")
            f.write(f"  0x{ref_off:08x} -> 0x{target:08x}: {sig}\n")

        print(f"\nResults written to {OUTPUT_PATH}")

if __name__ == "__main__":
    main()
