#!/usr/bin/env python3
"""Find direct ARM64 B/BL references in this specific Bedrock library.

Static analysis only: a branch is not proof that bytes are reachable instructions,
that the target is callable, or that the target has a particular ABI. Indirect
calls and other executable sections are not included. No third-party modules
are required. The Minecraft library is not distributed by this repository.
"""

import argparse
import struct
import sys
from pathlib import Path

from analyze_tradecycling import EXPECTED_SHA256, executable_segments, read_virtual, sha256_file

TEXT_START, TEXT_END = 0x6834D60, 0x135D3F00
CHUNK = 4 * 1024 * 1024


def branch_targets(data, start, targets):
    """Yield (address, B/BL, target) for aligned immediate branches to targets."""
    if start % 4 or len(data) % 4:
        raise ValueError("unaligned instruction data")
    for offset, (word,) in enumerate(struct.iter_unpack('<I', data)):
        if word & 0x7c000000 != 0x14000000:
            continue
        immediate = word & 0x03ffffff
        if immediate & 0x02000000:
            immediate -= 0x04000000
        address = start + offset * 4
        target = address + immediate * 4
        if target in targets:
            yield address, 'BL' if word & 0x80000000 else 'B', target


def address_arg(value):
    try:
        address = int(value, 0)
    except ValueError as exc:
        raise argparse.ArgumentTypeError('address must be an integer, e.g. 0xc4ab3ac') from exc
    if address < 0 or address % 4:
        raise argparse.ArgumentTypeError('address must be non-negative and 4-byte aligned')
    return address


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('library', type=Path)
    parser.add_argument('targets', nargs='+', type=address_arg, help='ELF virtual addresses, e.g. 0xc4ab3ac')
    args = parser.parse_args()
    if sha256_file(args.library) != EXPECTED_SHA256:
        parser.error('unsupported library SHA-256; refusing build-specific addresses')
    targets = set(args.targets)
    with args.library.open('rb') as f:
        segments = executable_segments(f)
        for start in range(TEXT_START, TEXT_END, CHUNK):
            data = read_virtual(f, segments, start, min(start + CHUNK, TEXT_END))
            for addr, opcode, target in branch_targets(data, start, targets):
                print(f'{addr:#x} {opcode} {target:#x}')
    print('Static candidates only; indirect calls and reachability are not resolved.', file=sys.stderr)


if __name__ == '__main__':
    try:
        main()
    except (ValueError, OSError) as exc:
        print(f'error: {exc}', file=sys.stderr)
        sys.exit(1)
