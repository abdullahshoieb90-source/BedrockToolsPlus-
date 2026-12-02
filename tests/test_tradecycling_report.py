"""Regression tests for conservative Ghidra-output auditing."""
import importlib.util
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('trade_report', ROOT / 'scripts/audit_tradecycling_report.py')
report = importlib.util.module_from_spec(spec)
spec.loader.exec_module(report)


class TradeReportTest(unittest.TestCase):
    def test_warnings_outside_flow_and_unknown_registers_are_flagged(self):
        text = '''=== x 0x1000..0x1010 ===
CREATED
=== y 0x2000..0x2010 ===
CREATED
=== DECOMPILE x ===
SUCCESS
/* WARNING: bad flow */
func_0x9999();
goto LAB_00001004;
goto LAB_00002000;
goto joined_r0x00003000;
goto code_r0x00004000;
long unaff_x19;
=== DECOMPILE y ===
SUCCESS
LAB_0000200c:
'''
        x, y = report.audit(text)
        self.assertTrue(x['success'])
        self.assertEqual(x['warnings'], 1)
        self.assertTrue(x['unknown_registers'])
        self.assertEqual(x['out_of_range_labels'], [0x2000, 0x3000, 0x4000])
        self.assertEqual(y['out_of_range_labels'], [])
        self.assertEqual(y['warnings'], 0)
        self.assertFalse(y['unknown_registers'])

    def test_failed_decompilation_is_not_success(self):
        [x] = report.audit('=== x 0x1000..0x1010 ===\n=== DECOMPILE x ===\nFAILED: timeout\n')
        self.assertFalse(x['success'])

    def test_rejects_missing_duplicate_and_invalid_entries(self):
        examples = ['', '=== x 0x1010..0x1000 ===\n',
                    '=== x 0x1000..0x1010 ===\n=== DECOMPILE y ===\nSUCCESS\n',
                    '=== x 0x1000..0x1010 ===\n',
                    '=== x 0x1000..0x1010 ===\n=== x 0x2000..0x2010 ===\n']
        for example in examples:
            with self.subTest(example=example), self.assertRaises(ValueError):
                report.audit(example)


if __name__ == '__main__':
    unittest.main()
