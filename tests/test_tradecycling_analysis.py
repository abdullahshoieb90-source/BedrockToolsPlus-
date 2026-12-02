"""Unit tests for the offline trade research helper; no Minecraft binary needed."""
import importlib.util
import io
from pathlib import Path
import struct
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("trade_analysis", ROOT / "scripts/analyze_tradecycling.py")
analysis = importlib.util.module_from_spec(spec)
spec.loader.exec_module(analysis)


def elf_fixture(machine=183, flags=5):
    data = bytearray(0x120)
    data[:6] = b"\x7fELF\x02\x01"
    struct.pack_into("<H", data, 18, machine)
    struct.pack_into("<Q", data, 32, 64)
    struct.pack_into("<HH", data, 54, 56, 1)
    # Program file offset and virtual address intentionally differ.
    struct.pack_into("<IIQQQQQQ", data, 64, 1, flags, 0x100, 0x4000, 0, 0x20, 0x20, 0x1000)
    data[0x100:0x108] = b"\x01\x02\x03\x04\x05\x06\x07\x08"
    return io.BytesIO(data)


class TradeAnalysisTest(unittest.TestCase):
    def test_screen_trace_ranges_are_valid_aligned_and_present(self):
        names = ('trade2-screen-initial-counts', 'trade2-controller-counts-wrapper',
                 'trade2-model-counts', 'trade2-screen-tick', 'base-screen-tick-tail',
                 'manager-get-slot', 'component-definition-copy',
                 'component-explicit-definition-copy', 'trade-table-lookup',
                 'actor-init-and-load', 'trade-component-save', 'trade-component-load',
                 'trade-notify-candidate', 'recipe-field-accessors', 'trade-xp-setter-candidate',
                 'profession-lock-candidate', 'profession-query-candidate',
                 'profession-set-candidate', 'legacy-tier-getter-candidate',
                 'generation-tier-loop-entry', 'trade-tier-setter-candidate',
                 'max-trade-tier-setter-candidate', 'recipe-net-id-helper-candidate')
        for name in names:
            with self.subTest(name=name):
                start, end = analysis.RANGES[name]
                self.assertEqual(start % 4, 0)
                self.assertEqual(end % 4, 0)
                self.assertGreater(end, start)
        self.assertEqual(analysis.RANGES['manager-get-slot'], (0x10168004, 0x10168224))

    def test_maps_virtual_addresses_through_executable_load_segment(self):
        f = elf_fixture()
        segments = analysis.executable_segments(f)
        self.assertEqual(analysis.read_virtual(f, segments, 0x4000, 0x4008),
                         b"\x01\x02\x03\x04\x05\x06\x07\x08")
        with self.assertRaises(ValueError):
            analysis.read_virtual(f, segments, 0x3ffc, 0x4004)
        with self.assertRaises(ValueError):
            analysis.read_virtual(f, segments, 0x4001, 0x4008)
        with self.assertRaises(ValueError):
            analysis.read_virtual(f, segments, 0x401c, 0x4024)

    def test_save_key_verification_reads_file_backed_data_and_rejects_mismatch(self):
        f = elf_fixture(flags=4)
        data = bytearray(f.getvalue())
        data[0x103:0x10a] = b"Offers\0"
        f = io.BytesIO(data)
        segments = analysis.load_segments(f, executable_only=False)
        analysis.verify_save_keys(f, segments, {0x4003: b"Offers"})
        with self.assertRaises(ValueError):
            analysis.verify_save_keys(f, segments, {0x4003: b"Offer"})
        with self.assertRaises(ValueError):
            analysis.verify_save_keys(f, segments, {0x401e: b"abc"})
        with self.assertRaises(ValueError):
            analysis.executable_segments(f)

    def test_rejects_wrong_architecture_and_non_executable_segments(self):
        for f in (io.BytesIO(b"bad"), elf_fixture(machine=62), elf_fixture(flags=4)):
            with self.assertRaises(ValueError):
                analysis.executable_segments(f)

    def test_truncated_program_header_is_rejected(self):
        f = elf_fixture()
        data = bytearray(f.getvalue())
        struct.pack_into("<Q", data, 32, len(data) + 1)
        with self.assertRaises(ValueError):
            analysis.executable_segments(io.BytesIO(data))


if __name__ == "__main__":
    unittest.main()
