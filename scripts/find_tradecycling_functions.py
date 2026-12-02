#!/usr/bin/env python3
"""Look up unwind FDE ranges in the specific Android Bedrock build.

FDEs are compiler unwind ranges, useful for bounding analysis, but they do not
prove type signatures, exact logical function boundaries, reachability, thread
safety, or that a game operation is safe. This is read-only and SHA-gated.
"""

import argparse
import struct
import sys
from pathlib import Path

from analyze_tradecycling import EXPECTED_SHA256, executable_segments, read_virtual, sha256_file
from find_tradecycling_branches import address_arg, TEXT_START, TEXT_END

# Valid only for EXPECTED_SHA256. ELF virtual addresses, not process offsets.
HEADER_START, HEADER_END = 0x40F7DC4, 0x4702A70
FRAME_START, FRAME_END = 0x4702A70, 0x6834D60


def lookup_fde(header, header_address, address, read_fde):
    """Return (start, end, FDE address) or None for this build's GNU EH header.

    Header encoding: pcrel sdata4, udata4 count, datarel sdata4 table.
    Each frame is checked against the independently indexed start. This parser
    intentionally rejects other encodings and is not a general DWARF parser.
    """
    if len(header) < 12 or header[:4] != b'\x01\x1b\x03\x3b':
        raise ValueError('unsupported or truncated GNU EH header')
    count = struct.unpack_from('<I', header, 8)[0]
    if count > (len(header) - 12) // 8:
        raise ValueError('truncated GNU EH frame table')

    def entry(index):
        start_rel, fde_rel = struct.unpack_from('<ii', header, 12 + index * 8)
        return header_address + start_rel, header_address + fde_rel

    lo, hi = 0, count
    while lo < hi:
        mid = (lo + hi) // 2
        if entry(mid)[0] <= address:
            lo = mid + 1
        else:
            hi = mid
    if not lo:
        return None
    start, frame_addr = entry(lo - 1)
    raw = read_fde(frame_addr)
    if len(raw) != 16:
        raise ValueError('truncated FDE')
    size, cie_delta, initial_rel, length = struct.unpack('<IIiI', raw)
    # This build's FDEs have a 32-bit length and pcrel-sdata4 initial address.
    if size < 12 or size == 0xffffffff or not cie_delta:
        raise ValueError('unsupported FDE')
    if frame_addr + 8 + initial_rel != start or not length:
        raise ValueError('inconsistent FDE and index')
    end = start + length
    if address >= end:
        return None
    return start, end, frame_addr


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('library', type=Path)
    parser.add_argument('addresses', nargs='+', type=address_arg)
    args = parser.parse_args()
    if sha256_file(args.library) != EXPECTED_SHA256:
        parser.error('unsupported library SHA-256; refusing build-specific addresses')
    with args.library.open('rb') as f:
        segments = executable_segments(f)
        header = read_virtual(f, segments, HEADER_START, HEADER_END)

        def read_frame(address):
            if address < FRAME_START or address + 16 > FRAME_END:
                raise ValueError('FDE outside expected frame section')
            return read_virtual(f, segments, address, address + 16)

        for address in args.addresses:
            found = lookup_fde(header, HEADER_START, address, read_frame)
            if found is None:
                print(f'{address:#x}: no indexed FDE covers address')
                continue
            start, end, fde = found
            if start < TEXT_START or end > TEXT_END:
                raise ValueError('FDE outside expected text section')
            print(f'{address:#x}: FDE {fde:#x}, range [{start:#x}, {end:#x})')
    print('Unwind ranges only; signatures and runtime behavior remain unverified.', file=sys.stderr)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError) as exc:
        print(f'error: {exc}', file=sys.stderr)
        sys.exit(1)
