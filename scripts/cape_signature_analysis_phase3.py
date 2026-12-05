"""
Phase 3: Extract function signatures from cape-related LDR sites
================================================================

We found direct LDR accesses to mCapeImage (0xA8) and mCapeId (0x150).
Now we:
1. Find function prologues near these LDR sites (function boundaries)
2. Extract byte signatures from function starts
3. Look for repeated patterns that make good unique signatures
4. Output signatures ready for Signatures.cpp
"""

from pathlib import Path
import struct
import re
import sys

LIB_PATH = Path("/content/drive/MyDrive/libminecraftpe.so")
OUTPUT_PATH = Path("/content/cape_signatures_phase3.txt")

# Key LDR sites from Phase 2
MCAPEIMAGE_SITES = [
    0x039568a0, 0x0399b0a8, 0x03e93684, 0x03f0e9f8,
    0x03f878d4, 0x03fb2c7c,
    0x068f9f40, 0x06dd7c9c, 0x06dd7db4, 0x06dd7ea0,
    0x06dd7fb4, 0x06dd80b0, 0x06dd8290, 0x06dd8394,
    0x06dd8480, 0x06dd85f4, 0x06dd86f8, 0x06dd87fc,
    0x06dd88e8, 0x06dd8abc,
]

MCAPEID_SITES = [
    0x02882704, 0x02899990, 0x028e6df0, 0x0299e46c, 0x029cce40,
    0x068c4a60, 0x068f86d4, 0x068f87e4, 0x068f9d1c,
    0x06976fbc, 0x069946b8, 0x069950f8,
    0x06a8559c, 0x06a85778, 0x06a925f8,
    0x06b9ff78, 0x06ba0240, 0x06ba02f8,
    0x06be3cbc, 0x06f18810,
]

def read_u32(data, off):
    return struct.unpack_from("<I", data, off)[0]

def read_u64(data, off):
    return struct.unpack_from("<Q", data, off)[0]

def hex_bytes(data, off, length):
    return " ".join(f"{b:02x}" for b in data[off:off+length])

def find_function_start(data, insn_off, scan_back=0x200):
    """
    Scan backwards from an instruction to find a likely function start.
    Function prologue on AArch64 typically starts with:
      stp x29, x30, [sp, #imm]!   -> 0xA9000000 | imm (with sign)
      or stp x29, x30, [sp, #-imm]! -> 0xA9010000 | imm
    We look for a pattern that looks like a function entry.
    """
    start = max(0, insn_off - scan_back)
    for i in range(insn_off - 4, start - 4, -4):
        insn = read_u32(data, i)
        # STP x29, x30, [sp, #-imm]! : 0xA9017FF0 (approx)
        # Pattern: 0b10101001xxxxxxxxxxxxxxxxxxxxxxxxxxxxx
        if (insn & 0xFF000000) == 0xA9000000:
            # Check if it's stp x29, x30
            # Bits: opc=10 (bits 31-30), 00 (29-28), 1 (27), 00000 (26-22 = x30), x29 = 00000 (21-17)
            # Actually let's just look for common prologue patterns
            if (insn & 0xFFE00000) == 0xA9000000:  # stp pair
                return i
        # Also check for MOV x29, SP or SUB sp, sp, #imm
        if (insn & 0xFFFFFFFF) == 0x910003FD:  # MOV x29, SP
            return i
        if (insn & 0xFFC00000) == 0x91000000:  # ADD/SUB sp, sp, #imm
            rd = insn & 0x1F
            if rd == 0x1F:  # sp
                return i
    return None

def extract_signature(data, off, length=32):
    """Extract a byte signature starting at off."""
    chunk = data[off:off+length]
    return " ".join(f"{b:02x}" for b in chunk)

def is_unique_signature(data, sig_bytes, min_gap=0x1000):
    """Check if a byte sequence appears only once (or few times) in the binary."""
    count = 0
    start = 0
    while True:
        idx = data.find(sig_bytes, start)
        if idx == -1:
            break
        count += 1
        start = idx + 1
        if count > 3:
            return False, count
    return count <= 3, count

def main():
    data = LIB_PATH.read_bytes()
    print(f"Loaded {len(data):,} bytes\n")

    results = []

    with open(OUTPUT_PATH, "w") as f:
        f.write("=== Phase 3: Cape Function Signatures ===\n\n")

        for label, sites in [("mCapeImage (0xA8)", MCAPEIMAGE_SITES), ("mCapeId (0x150)", MCAPEID_SITES)]:
            print(f"\n{'='*70}")
            print(f"ANALYZING: {label}")
            print(f"{'='*70}")
            f.write(f"\n{'='*70}\n")
            f.write(f"ANALYZING: {label}\n")
            f.write(f"{'='*70}\n")

            for site in sites:
                # Find function start near this LDR
                func_start = find_function_start(data, site)
                
                if func_start is not None:
                    # Check distance
                    dist = site - func_start
                    sig = extract_signature(data, func_start, 32)
                    sig_bytes = data[func_start:func_start+16]
                    unique, count = is_unique_signature(data, sig_bytes)
                    
                    status = "UNIQUE" if unique else f"REPEATED ({count}x)"
                    print(f"\nSite 0x{site:08x} -> Func start 0x{func_start:08x} (dist={dist}) [{status}]")
                    print(f"  Signature (32 bytes): {sig}")
                    
                    f.write(f"\nSite 0x{site:08x} -> Func start 0x{func_start:08x} (dist={dist}) [{status}]\n")
                    f.write(f"  Signature (32 bytes): {sig}\n")
                    
                    results.append({
                        "site": site,
                        "func_start": func_start,
                        "label": label,
                        "signature": sig,
                        "unique": unique,
                        "count": count,
                    })
                else:
                    print(f"\nSite 0x{site:08x}: No function start found nearby")
                    f.write(f"\nSite 0x{site:08x}: No function start found nearby\n")

        # Also look for repeated patterns among mCapeId sites
        print(f"\n{'='*70}")
        print("LOOKING FOR REPEATED PATTERNS IN mCapeId ACCESSES")
        print(f"{'='*70}")
        f.write(f"\n{'='*70}\n")
        f.write("LOOKING FOR REPEATED PATTERNS IN mCapeId ACCESSES\n")
        f.write(f"{'='*70}\n")

        # Extract 16 bytes around each mCapeId LDR and look for matches
        patterns = {}
        for site in MCAPEID_SITES:
            chunk = data[site:site+16]
            chunk_hex = " ".join(f"{b:02x}" for b in chunk)
            if chunk_hex not in patterns:
                patterns[chunk_hex] = []
            patterns[chunk_hex].append(site)

        for pattern_hex, sites_list in patterns.items():
            if len(sites_list) > 1:
                print(f"\nPattern '{pattern_hex}' found at {len(sites_list)} sites:")
                for s in sites_list:
                    print(f"  0x{s:08x}")
                f.write(f"\nPattern '{pattern_hex}' found at {len(sites_list)} sites:\n")
                for s in sites_list:
                    f.write(f"  0x{s:08x}\n")

        print(f"\nResults written to {OUTPUT_PATH}")

if __name__ == "__main__":
    main()
