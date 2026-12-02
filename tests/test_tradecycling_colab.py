"""Static checks for the read-only Colab research notebook (no Ghidra required)."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
NOTEBOOK = ROOT / "tools/trade_cycling_colab.ipynb"


class TradeCyclingNotebookTest(unittest.TestCase):
    def test_notebook_has_compilable_python_and_is_unexecuted(self):
        nb = json.loads(NOTEBOOK.read_text(encoding="utf-8"))
        self.assertEqual(nb["nbformat"], 4)
        code = [cell for cell in nb["cells"] if cell["cell_type"] == "code"]
        self.assertGreaterEqual(len(code), 5)
        for cell in code:
            self.assertIsNone(cell["execution_count"])
            self.assertEqual(cell["outputs"], [])
            compile("".join(cell["source"]), "<colab>", "exec")

    def test_executable_permissions_restored_before_ghidra_runs(self):
        nb = json.loads(NOTEBOOK.read_text(encoding="utf-8"))
        source = "\n".join("".join(cell["source"]) for cell in nb["cells"])
        self.assertIn("entry.external_attr >> 16", source)
        self.assertIn("path.chmod(path.stat().st_mode | mode)", source)
        self.assertIn("('analyzeHeadless', 'decompile')", source)
        self.assertIn("JDK_JAVA_OPTIONS", source)
        self.assertIn("-Xlog:os+container=off", source)
        self.assertLess(source.index("path.chmod"), source.index("result = subprocess.run(cmd"))

    def test_provenance_checks_and_small_output(self):
        nb = json.loads(NOTEBOOK.read_text(encoding="utf-8"))
        source = "\n".join("".join(cell["source"]) for cell in nb["cells"])
        self.assertIn("3c24bf3a20471be41449f1e5cd9354c657995468e412d1631d9828b3f3824892", source)
        self.assertIn("795a02076af16257bd6f3f4736c4fc152ce9ff1f95df35cd47e2adc086e037a6", source)
        self.assertIn("archive.write(REPORT, 'tradecycling_report.txt')", source)
        self.assertIn("archive.write(LOG, 'ghidra_log.txt')", source)
        self.assertNotIn("archive.write(LIBRARY", source)
        self.assertNotIn("archive.write(RAW", source)


if __name__ == "__main__":
    unittest.main()
