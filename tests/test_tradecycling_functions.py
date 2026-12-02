"""FDE range lookup tests with synthetic EH data; no game binary required."""
import importlib.util
from pathlib import Path
import struct
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
try:
    spec = importlib.util.spec_from_file_location('trade_functions', ROOT / 'scripts/find_tradecycling_functions.py')
    functions = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(functions)
finally:
    sys.path.pop(0)


def fixtures():
    base = 0x1000
    header = b'\x01\x1b\x03\x3b' + struct.pack('<iI', 0, 2)
    header += struct.pack('<iiii', 0x1000, 0x3000, 0x1100, 0x3020)
    frames = {
        0x4000: struct.pack('<IIiI', 12, 4, 0x2000 - 0x4008, 0x20),
        0x4020: struct.pack('<IIiI', 12, 4, 0x2100 - 0x4028, 0x10),
    }
    return base, header, frames


class FdeLookupTest(unittest.TestCase):
    def test_bounded_ghidra_script_compiles_and_restricts_flow(self):
        source = (ROOT / 'tools/tradecycling_ghidra_bounded.py').read_text(encoding='utf-8')
        compile(source, '<ghidra-jython>', 'exec')
        self.assertIn('AddressSet(address, toAddr(end - 1))', source)
        self.assertIn('DisassembleCommand(address, restricted, True)', source)
        self.assertIn("'bounded_' + name, address, restricted, SourceType.USER_DEFINED", source)
        self.assertIn('overlapping unwind ranges', source)

    def test_start_interior_gaps_and_end(self):
        base, header, frames = fixtures()
        read = frames.__getitem__
        self.assertIsNone(functions.lookup_fde(header, base, 0x1ffc, read))
        self.assertEqual(functions.lookup_fde(header, base, 0x2000, read), (0x2000, 0x2020, 0x4000))
        self.assertEqual(functions.lookup_fde(header, base, 0x201c, read), (0x2000, 0x2020, 0x4000))
        self.assertIsNone(functions.lookup_fde(header, base, 0x2020, read))
        self.assertEqual(functions.lookup_fde(header, base, 0x210c, read), (0x2100, 0x2110, 0x4020))
        self.assertIsNone(functions.lookup_fde(header, base, 0x2110, read))

    def test_rejects_invalid_header_and_frames(self):
        base, header, frames = fixtures()
        with self.assertRaises(ValueError):
            functions.lookup_fde(b'bad', base, 0x2000, frames.__getitem__)
        with self.assertRaises(ValueError):
            functions.lookup_fde(header[:-1], base, 0x2000, frames.__getitem__)
        with self.assertRaises(ValueError):
            functions.lookup_fde(header, base, 0x2000, lambda _: b'bad')
        with self.assertRaises(ValueError):
            functions.lookup_fde(header, base, 0x2000, lambda _: struct.pack('<IIiI', 12, 4, 0, 32))
        with self.assertRaises(ValueError):
            functions.lookup_fde(header, base, 0x2000, lambda _: struct.pack('<IIiI', 12, 0, 0, 32))


if __name__ == '__main__':
    unittest.main()
