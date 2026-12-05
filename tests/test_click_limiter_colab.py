"""Validate the read-only Click Limiter Colab notebook without a real library.

The notebook is the hand-off surface for the vtable derivation: the user runs it
in Colab against the 342 MB libminecraftpe.so on their Drive, and sends back a
report. It cannot be executed here (no library, no Drive), so these tests check
the properties that would silently rot:

  * every code cell compiles and ships unexecuted, so nothing stale is baked in
  * the repository paths it fetches still exist, and its ref list starts at main
    - a renamed script would otherwise 404 in the user's Colab, not in CI
  * it stays read-only: the library is hashed and scanned, never written, and the
    zip it saves holds the report only, never the library or a copy of it
  * capstone stays optional, since the script's own fallback is the point

Run with: python3 -m unittest discover -s tests -p 'test_*.py'
"""
import ast
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
NOTEBOOK = ROOT / "tools" / "click_limiter_colab.ipynb"


def cells():
    return json.loads(NOTEBOOK.read_text(encoding="utf-8"))["cells"]


def sources():
    return ["".join(cell["source"]) for cell in cells()]


def assigned(tree, name):
    """The literal bound to `name` anywhere in a parsed cell."""
    for node in ast.walk(tree):
        if isinstance(node, ast.Assign):
            for target in node.targets:
                if isinstance(target, ast.Name) and target.id == name:
                    return ast.literal_eval(node.value)
    raise AssertionError(f"{name} is not assigned a literal in this notebook")


class ClickLimiterNotebookTest(unittest.TestCase):
    def test_unexecuted_compilable_cells(self):
        notebook = json.loads(NOTEBOOK.read_text(encoding="utf-8"))
        self.assertEqual(notebook["nbformat"], 4)
        code = [cell for cell in notebook["cells"] if cell["cell_type"] == "code"]
        self.assertGreaterEqual(len(code), 5)
        for cell in code:
            self.assertIsNone(cell["execution_count"])
            self.assertEqual(cell["outputs"], [])
            compile("".join(cell["source"]), "<colab>", "exec")

    def test_fetched_paths_exist_in_the_repository(self):
        # The notebook curls these from GitHub at run time, so a rename here would
        # surface as a 404 in the user's Colab session rather than as a test
        # failure. Checking the working tree keeps the two in step.
        tree = ast.parse(sources()[3])
        files = assigned(tree, "FILES")
        self.assertEqual(
            set(files.values()),
            {"scripts/verify_signatures.py",
             "scripts/find_clicklimiter_vtable.py",
             "src/core/memory/Signatures.cpp"},
        )
        for repo_path in files.values():
            with self.subTest(path=repo_path):
                self.assertTrue((ROOT / repo_path).is_file(), repo_path)

    def test_tries_the_default_branch_first_and_can_fall_back(self):
        refs = assigned(ast.parse(sources()[3]), "REFS")
        self.assertEqual(refs[0], "main")
        self.assertGreaterEqual(len(refs), 1)
        for ref in refs:
            self.assertNotIn(" ", ref)

    def test_passes_the_fetched_pattern_source_and_a_json_report(self):
        runner = sources()[4]
        self.assertIn("'--source', str(WORK / 'Signatures.cpp')", runner)
        self.assertIn("'--json', str(JSON_REPORT)", runner)
        # The script's own default source path points inside a checkout, which a
        # Colab session does not have, so it must always be overridden.
        self.assertIn("find_clicklimiter_vtable.py", runner)

    def test_capstone_stays_optional(self):
        fetch = sources()[3]
        self.assertIn("except ImportError:", fetch)
        self.assertIn("capstone غير متوفر", fetch)
        # The script must never hard-require it either.
        script = (ROOT / "scripts" / "find_clicklimiter_vtable.py").read_text(encoding="utf-8")
        self.assertIn("except ImportError:", script)
        self.assertNotIn("\nimport capstone\n", script)

    def test_the_saved_bundle_never_contains_the_library(self):
        saver = sources()[5]
        for allowed in ("click_limiter_report.txt", "click_limiter_report.json",
                        "analysis_log.txt"):
            self.assertIn(allowed, saver)
        self.assertNotIn("archive.write(LIBRARY", saver)
        self.assertNotIn("archive.write(SHA256", saver)
        self.assertNotIn("shutil.copy", "\n".join(sources()))
        # A report that is only worth something if it names the build it came
        # from, so the hash and size have to be in the bundle.
        identity = sources()[2]
        self.assertIn("sha256", identity)
        self.assertIn("st_size", identity)

    def test_the_library_is_only_read(self):
        # No cell may open the library for writing, truncate it, or unlink it.
        for index, source in enumerate(sources()):
            with self.subTest(cell=index):
                self.assertNotIn("'wb'", source)
                self.assertNotIn(".unlink(", source)
                self.assertNotIn("write_bytes(LIBRARY", source)
        # The identity cell opens it read-only and in chunks, since 342 MB should
        # not be slurped just to hash it.
        self.assertIn("open(path, 'rb')", sources()[2])

    def test_a_refused_derivation_is_still_reported_not_hidden(self):
        # Exit status 1 means "anchors did not line up, paste nothing"; the
        # notebook has to explain that rather than look like a crash.
        runner = sources()[4]
        for status in ("0", "1", "2"):
            self.assertIn(status, runner)
        self.assertIn("لم يتم التحقق", runner)
        saver = sources()[5]
        self.assertIn("verified", saver)
        self.assertIn("problems", saver)
        self.assertIn("أرسل لي الملف على أي حال", saver)


if __name__ == "__main__":
    unittest.main()
