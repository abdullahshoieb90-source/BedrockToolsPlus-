#!/usr/bin/env python3
"""Audit bounded Ghidra research output for signs of incorrect flow.

This does not validate decompilation, signatures, game ABI, or runtime safety.
It is intentionally conservative: unflagged output is NOT proof of correctness.
No proprietary report is included or modified by this tool.
"""

import argparse
import re
from pathlib import Path

DECLARATION = re.compile(r'^=== ([A-Za-z0-9_]+) (0x[0-9a-fA-F]+)\.\.(0x[0-9a-fA-F]+) ===$', re.M)
DECOMPILATION = re.compile(r'^=== DECOMPILE ([A-Za-z0-9_]+) ===$', re.M)
# Only labels, not called-function addresses or ordinary constants.
FLOW_ADDRESS = re.compile(r'\b(?:LAB_0*|joined_r0x0*|code_r0x0*)([0-9a-fA-F]+)\b')


def audit(text):
    ranges = {}
    for m in DECLARATION.finditer(text):
        name, start, end = m.group(1), int(m.group(2), 16), int(m.group(3), 16)
        if name in ranges or end <= start:
            raise ValueError('duplicate or invalid range: ' + name)
        ranges[name] = (start, end)
    if not ranges:
        raise ValueError('no bounded function declarations')
    blocks = list(DECOMPILATION.finditer(text))
    results = []
    seen = set()
    for n, match in enumerate(blocks):
        name = match.group(1)
        if name not in ranges or name in seen:
            raise ValueError('missing or duplicate function declaration: ' + name)
        seen.add(name)
        end_pos = blocks[n + 1].start() if n + 1 < len(blocks) else len(text)
        body = text[match.end():end_pos]
        start, end = ranges[name]
        labels = sorted({int(m.group(1), 16) for m in FLOW_ADDRESS.finditer(body)})
        outside = [address for address in labels if not start <= address < end]
        results.append({
            'name': name,
            'success': bool(re.search(r'^SUCCESS$', body, re.M)),
            'warnings': len(re.findall(r'\bWARNING:', body)),
            'unknown_registers': bool(re.search(r'\b(?:unaff|extraout)_[a-zA-Z0-9_]+', body)),
            'out_of_range_labels': outside,
        })
    if seen != set(ranges):
        raise ValueError('one or more decompilations are missing')
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path)
    args = parser.parse_args()
    for result in audit(args.report.read_text(encoding='utf-8', errors='replace')):
        outside = ','.join(hex(addr) for addr in result['out_of_range_labels']) or '-'
        print('{}: decompiler_success={} warnings={} unknown_registers={} outside_labels={}'.format(
            result['name'], result['success'], result['warnings'], result['unknown_registers'], outside))
    print('Flags are not exhaustive; no output proves a function is safe or correct.')


if __name__ == '__main__':
    main()
