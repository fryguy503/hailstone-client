"""The CI check must report a missing or stale editor catalogue without rewriting it."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


class CatalogueCheck(unittest.TestCase):
    def test_check_is_read_only(self):
        generator = Path(__file__).resolve().parents[1] / "tools" / "gen_tlo_catalog.py"
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "data" / "tlo.json"
            command = [sys.executable, str(generator), "--out", str(output)]

            def run(*flags, expected=0):
                result = subprocess.run([*command, *flags], capture_output=True, text=True)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)

            run("--check", expected=1)
            self.assertFalse(output.parent.exists())
            run()
            run("--check")
            run("--check", "--src", str(Path(tmp) / "missing.cpp"), expected=1)
            output.write_bytes(b"stale")
            run("--check", expected=1)
            self.assertEqual(output.read_bytes(), b"stale")
