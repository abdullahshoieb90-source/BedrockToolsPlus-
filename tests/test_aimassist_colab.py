"""Guard the Aim Assist Colab verification kit against drift.

Run with: python3 -m unittest tests.test_aimassist_colab

The Colab notebook (tools/aimassist_colab_verify.ipynb) fetches
scripts/verify_aimassist_signatures.py, whose embedded byte patterns are a
copy of the SignatureId table in src/core/memory/Signatures.cpp. If the
C++ patterns change and the script does not, the notebook would verify
yesterday's signatures against the user's libminecraftpe.so and report a
false CONSISTENT. These tests fail on any such drift, run the script's
synthetic selftest, and check the notebook is well-formed.
"""

import importlib.util
import json
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "verify_aimassist_signatures.py"
NOTEBOOK = ROOT / "tools" / "aimassist_colab_verify.ipynb"
CPP = ROOT / "src" / "core" / "memory" / "Signatures.cpp"


def load_script():
    spec = importlib.util.spec_from_file_location("verify_aimassist", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class AimAssistColabTest(unittest.TestCase):
    def test_embedded_patterns_match_cpp_table(self):
        module = load_script()
        extracted = module.extract_patterns_from_cpp(CPP)
        self.assertEqual(set(extracted), set(module.REQUIRED))
        drift = [
            name for name in module.REQUIRED
            if extracted[name] != module.PATTERNS[name]
        ]
        self.assertEqual(drift, [], f"embedded patterns drift from Signatures.cpp: {drift}")

    def test_script_selftest(self):
        result = subprocess.run(
            [sys.executable, str(SCRIPT), "--selftest"],
            capture_output=True, text=True, timeout=120,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("selftest passed", result.stdout)

    def test_notebook_shape_and_syntax(self):
        nb = json.loads(NOTEBOOK.read_text())
        self.assertEqual(nb["nbformat"], 4)
        sources = ["".join(cell.get("source", [])) for cell in nb["cells"]]
        joined = "\n".join(sources)
        self.assertIn("drive.mount", joined)
        self.assertIn("verify_aimassist_signatures.py", joined)
        self.assertIn("libminecraftpe.so", joined)
        self.assertIn("AimAssist_Verification", joined)
        module = load_script()
        self.assertIn(f'REQUIRED_VERSION = "{module.SCRIPT_VERSION}"', joined)
        # Every code cell must at least parse (google.colab is only
        # importable inside Colab itself, so this is a syntax check).
        for i, cell in enumerate(nb["cells"]):
            if cell["cell_type"] == "code":
                compile("".join(cell["source"]), f"cell{i}", "exec")


if __name__ == "__main__":
    unittest.main()
