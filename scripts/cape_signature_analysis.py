"""
Cape Signature Analysis for libminecraftpe.so (Minecraft Bedrock 1.26.66)
==========================================================================

Upload this script to Google Colab, mount your Drive, and run the cells.
It searches libminecraftpe.so for cape-related code patterns so we can
extract the signatures needed to hook cape rendering in BedrockToolsPlus.

Required on Drive:
  - libminecraftpe.so (342 MB) or the split parts in libminecraftpe_parts/

What we look for:
  1. Cape render function (where the game draws the cape mesh)
  2. Player model cape data structure (vertices, UVs, texture)
  3. SerializedSkinImpl / cape image access
  4. VBO/IBO buffer updates for cape geometry

Results: prints candidate offsets and byte patterns to add to Signatures.cpp
"""

from pathlib import Path
import hashlib
import struct
import sys

# ---------------------------------------------------------------------------
# Configuration
# ---------------------------------------------------------------------------

# Path to libminecraftpe.so on the mounted Drive
LIB_PATH = Path("/content/drive/MyDrive/libminecraftpe.so")

# Or use the split parts folder
PARTS_DIR = Path("/content/drive/MyDrive/libminecraftpe_parts")

# Output file for results
OUTPUT_PATH = Path("/content/cape_signatures.txt")

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def read_so(path):
    """Read the full .so file into memory (Colab has ~12GB RAM, 342 MB is fine)."""
    data = path.read_bytes()
    print(f"Loaded {path.name}: {len(data):,} bytes ({len(data)/1024/1024:.1f} MB)")
    return data


def assemble_from_parts(parts_dir):
    """Reassemble libminecraftpe.so from split parts if the full file isn't available."""
    parts = sorted(parts_dir.glob("part-*.bin"))
    if not parts:
        return None
    print(f"Found {len(parts)} parts in {parts_dir}")
    data = b"".join(p.read_bytes() for p in parts)
    print(f"Reassembled: {len(data):,} bytes")
    return data


def find_all(data, pattern):
    """Find all occurrences of a byte pattern in data."""
    offsets = []
    start = 0
    while True:
        idx = data.find(pattern, start)
        if idx == -1:
            break
        offsets.append(idx)
        start = idx + 1
    return offsets


def find_pattern_regex(data, pattern_hex):
    """Find occurrences of a hex pattern with wildcards (??) using regex."""
    import re
    # Convert hex pattern with ?? wildcards to regex
    regex = ""
    for i in range(0, len(pattern_hex), 2):
        byte = pattern_hex[i:i+2]
        if byte == "??":
            regex += "."
        else:
            regex += f"\\x{byte}"
    compiled = re.compile(regex)
    return [m.start() for m in compiled.finditer(data)]


def read_u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def read_u64(data, offset):
    return struct.unpack_from("<Q", data, offset)[0]


def read_f32(data, offset):
    return struct.unpack_from("<f", data, offset)[0]


def hex_dump(data, offset, length=64):
    chunk = data[offset:offset+length]
    hex_str = " ".join(f"{b:02x}" for b in chunk)
    ascii_str = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
    return f"{offset:08x}  {hex_str:<{length*3}}  {ascii_str}"


# ---------------------------------------------------------------------------
# Cape-specific searches
# ---------------------------------------------------------------------------

# Known strings that appear near cape rendering code
CAPE_STRINGS = [
    b"cape",
    b"Cape",
    b"CAPE",
    b"mCape",
    b"capeImage",
    b"mCapeImage",
    b"CapeImage",
    b"capeTexture",
    b"capeColor",
    b"renderCape",
    b"CapeRenderer",
    b"mCapeId",
    b"capeGeometry",
]

# Common AArch64 instruction patterns we might look for
# (These are examples - actual patterns need to be discovered in the binary)

def search_strings(data):
    """Search for cape-related strings and report their offsets."""
    print("\n" + "="*70)
    print("SEARCHING FOR CAPE-RELATED STRINGS")
    print("="*70)
    
    results = {}
    for s in CAPE_STRINGS:
        offsets = find_all(data, s)
        results[s.decode()] = offsets
        if offsets:
            print(f"\n'{s.decode()}': {len(offsets)} occurrence(s)")
            for off in offsets[:10]:  # show first 10
                print(f"  0x{off:08x}: {hex_dump(data, off, 32)}")
            if len(offsets) > 10:
                print(f"  ... and {len(offsets)-10} more")
    return results


def search_arm64_bl_patterns(data):
    """
    Search for AArch64 BL (branch with link) instructions that might call
    cape-related functions. We look for patterns around string references.
    
    BL instruction encoding: 0x10000000 | imm26 (26-bit signed offset << 2)
    """
    print("\n" + "="*70)
    print("SEARCHING FOR ARM64 CALL PATTERNS NEAR CAPE STRINGS")
    print("="*70)
    
    # This is a starting point - real analysis needs disassembly
    # We look for the string "cape" and examine surrounding code
    cape_offsets = find_all(data, b"cape")
    
    candidates = []
    for off in cape_offsets[:20]:
        # Look 256 bytes before and after the string
        start = max(0, off - 256)
        end = min(len(data), off + 256)
        region = data[start:end]
        
        # Find BL instructions (opcode starts with 0x10000000)
        for i in range(0, len(region) - 4, 4):
            insn = struct.unpack_from("<I", region, i)[0]
            if (insn & 0x9F000000) == 0x10000000:  # BL instruction
                abs_off = start + i
                candidates.append(abs_off)
    
    # Deduplicate and sort
    candidates = sorted(set(candidates))
    print(f"Found {len(candidates)} potential BL instructions near 'cape' strings")
    for off in candidates[:20]:
        print(f"  0x{off:08x}: {hex_dump(data, off, 16)}")
    
    return candidates


def search_vtable_patterns(data):
    """
    Search for potential vtable entries related to cape rendering.
    Vtables are arrays of function pointers (8 bytes each on AArch64).
    """
    print("\n" + "="*70)
    print("SEARCHING FOR CAPE-RELATED VTABLE PATTERNS")
    print("="*70)
    
    # Look for strings and check nearby 8-byte aligned pointers
    cape_offsets = find_all(data, b"CapeRenderer")
    cape_offsets += find_all(data, b"mCape")
    
    candidates = []
    for off in cape_offsets:
        # Check 256 bytes around for aligned pointers
        start = max(0, off - 512)
        end = min(len(data), off + 512)
        for i in range(start, end - 8, 8):
            ptr = read_u64(data, i)
            # Pointer should be in code range (rough heuristic)
            if 0x100000000 < ptr < 0x1000000000:  # adjust based on actual base
                candidates.append((i, ptr))
    
    # Sort and deduplicate
    seen = set()
    unique = []
    for off, ptr in sorted(candidates):
        if off not in seen:
            seen.add(off)
            unique.append((off, ptr))
    
    print(f"Found {len(unique)} potential pointer references near cape strings")
    for off, ptr in unique[:20]:
        print(f"  0x{off:08x} -> 0x{ptr:016x}: {hex_dump(data, off, 16)}")
    
    return unique


def search_serialized_skin(data):
    """
    Search for SerializedSkinImpl layout references.
    We know: mCapeImage = 168, mCapeId = 336
    Look for code accessing offsets 168 (0xA8) and 336 (0x150) from a skin object.
    """
    print("\n" + "="*70)
    print("SEARCHING FOR SERIALIZED SKIN / CAPE IMAGE ACCESS")
    print("="*70)
    
    # Look for LDR instructions with offset 0xA8 (168) or 0x150 (336)
    # AArch64 LDR: 0xF8400000 | (offset << 10) | ...  (literal offset)
    # Or LDR with register offset
    
    # Simple approach: search for the string "CapeImage" and nearby code
    offsets = find_all(data, b"CapeImage")
    offsets += find_all(data, b"mCapeImage")
    
    print(f"Found {len(offsets)} occurrences of CapeImage/mCapeImage strings")
    for off in offsets[:20]:
        print(f"  0x{off:08x}: {hex_dump(data, off, 48)}")
    
    return offsets


def analyze_cape_functions(data):
    """
    Main analysis: search for cape rendering code and report candidates.
    """
    print("\n" + "#"*70)
    print("# CAPE SIGNATURE ANALYSIS - libminecraftpe.so")
    print("#"*70)
    
    # 1. String search
    string_results = search_strings(data)
    
    # 2. ARM64 call patterns near cape strings
    call_candidates = search_arm64_bl_patterns(data)
    
    # 3. Vtable/pointer patterns
    vtable_candidates = search_vtable_patterns(data)
    
    # 4. Serialized skin access
    skin_offsets = search_serialized_skin(data)
    
    # Write results
    with open(OUTPUT_PATH, "w") as f:
        f.write("=== Cape Signature Analysis Results ===\n\n")
        f.write(f"File: {LIB_PATH}\n")
        f.write(f"Size: {len(data):,} bytes\n\n")
        
        f.write("--- Cape Strings ---\n")
        for name, offs in string_results.items():
            f.write(f"{name}: {len(offs)} occurrence(s)\n")
            for o in offs[:10]:
                f.write(f"  0x{o:08x}\n")
        
        f.write("\n--- Potential BL Instructions Near Cape Strings ---\n")
        for off in call_candidates[:30]:
            f.write(f"  0x{off:08x}\n")
        
        f.write("\n--- Potential Pointer References Near Cape Strings ---\n")
        for off, ptr in vtable_candidates[:30]:
            f.write(f"  0x{off:08x} -> 0x{ptr:016x}\n")
        
        f.write("\n--- CapeImage/mCapeImage String Offsets ---\n")
        for off in skin_offsets[:30]:
            f.write(f"  0x{off:08x}\n")
    
    print(f"\nResults written to {OUTPUT_PATH}")
    
    return {
        "strings": string_results,
        "calls": call_candidates,
        "pointers": vtable_candidates,
        "skin": skin_offsets,
    }


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

if __name__ == "__main__":
    data = None
    
    if LIB_PATH.exists():
        data = read_so(LIB_PATH)
    elif PARTS_DIR.exists():
        data = assemble_from_parts(PARTS_DIR)
    
    if data is None:
        print("ERROR: Could not find libminecraftpe.so or parts directory.")
        print(f"  Expected: {LIB_PATH}")
        print(f"  Or: {PARTS_DIR}")
        sys.exit(1)
    
    results = analyze_cape_functions(data)
    
    print("\n" + "="*70)
    print("NEXT STEPS:")
    print("="*70)
    print("1. Review cape_signatures.txt for candidate offsets")
    print("2. Use a disassembler (Ghidra, IDA, objdump) to examine candidates")
    print("3. Add confirmed signatures to src/core/Signatures.cpp")
    print("4. Implement cape rendering hook in the CapeModule")
    print("="*70)
