"""Validate the read-only Auto Fishing Colab notebook without running Ghidra."""
import ast
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
NOTEBOOK = ROOT / "tools/auto_fishing_colab.ipynb"


class AutoFishingNotebookTest(unittest.TestCase):
    def test_unexecuted_compilable_cells(self):
        nb = json.loads(NOTEBOOK.read_text(encoding="utf-8"))
        self.assertEqual(nb["nbformat"], 4)
        code = [cell for cell in nb["cells"] if cell["cell_type"] == "code"]
        self.assertGreaterEqual(len(code), 5)
        for cell in code:
            self.assertIsNone(cell["execution_count"])
            self.assertEqual(cell["outputs"], [])
            compile("".join(cell["source"]), "<colab>", "exec")

    def test_bounded_targets_and_small_report(self):
        nb = json.loads(NOTEBOOK.read_text(encoding="utf-8"))
        source = "\n".join("".join(cell["source"]) for cell in nb["cells"])
        self.assertIn("3c24bf3a20471be41449f1e5cd9354c657995468e412d1631d9828b3f3824892", source)
        self.assertIn("795a02076af16257bd6f3f4736c4fc152ce9ff1f95df35cd47e2adc086e037a6", source)
        self.assertIn("AddressSet(address, toAddr(end - 1))", source)
        self.assertIn("-Xlog:os+container=off", source)
        self.assertIn("entry.external_attr >> 16", source)
        self.assertIn("archive.write(REPORT, 'autofishing_report.txt')", source)
        self.assertIn("archive.write(LOG, 'ghidra_log.txt')", source)
        self.assertNotIn("archive.write(LIBRARY", source)
        self.assertNotIn("archive.write(RAW", source)
        cell = "".join(nb["cells"][4]["source"])
        tree = ast.parse(cell)
        targets = next(ast.literal_eval(node.value) for node in tree.body
                       if isinstance(node, ast.Assign) and any(
                           isinstance(t, ast.Name) and t.id == 'TARGETS' for t in node.targets))
        self.assertEqual(len(targets), 8)
        spans = sorted((start, end) for _, start, end in targets)
        for start, end in spans:
            self.assertTrue(0x6834d60 <= start < end <= 0x135d3f00)
            self.assertEqual(start % 4, 0)
            self.assertEqual(end % 4, 0)
        for (_, end), (start, _) in zip(spans, spans[1:]):
            self.assertLessEqual(end, start)


if __name__ == "__main__":
    unittest.main()
