"""Tests of ARM64 immediate branch search; no proprietary binary required."""
import importlib.util
from pathlib import Path
import struct
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
try:
    spec = importlib.util.spec_from_file_location('trade_branches', ROOT / 'scripts/find_tradecycling_branches.py')
    branches = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(branches)
finally:
    sys.path.pop(0)


def encode_branch(addr, target, link):
    return (0x94000000 if link else 0x14000000) | (((target - addr) // 4) & 0x03ffffff)


class BranchSearchTest(unittest.TestCase):
    def test_forward_backward_and_tail_branch(self):
        data = struct.pack('<IIII', encode_branch(0x1000, 0x1010, True),
                           encode_branch(0x1004, 0xff0, False),
                           0xd63f0000, # BLR is an indirect call, not a direct branch
                           encode_branch(0x100c, 0xff0, True))
        self.assertEqual(list(branches.branch_targets(data, 0x1000, {0xff0, 0x1010})), [
            (0x1000, 'BL', 0x1010), (0x1004, 'B', 0xff0), (0x100c, 'BL', 0xff0)])
        self.assertEqual(list(branches.branch_targets(data, 0x1000, {0x2000})), [])

    def test_rejects_unaligned_data(self):
        with self.assertRaises(ValueError):
            list(branches.branch_targets(b'abc', 0x1000, set()))
        with self.assertRaises(ValueError):
            list(branches.branch_targets(b'abcd', 0x1001, set()))

    def test_target_validation(self):
        self.assertEqual(branches.address_arg('0xc4ab3ac'), 0xc4ab3ac)
        for value in ('-4', '0x101', 'not-an-address'):
            with self.assertRaises(branches.argparse.ArgumentTypeError):
                branches.address_arg(value)


if __name__ == '__main__':
    unittest.main()
