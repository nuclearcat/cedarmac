#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the reversible SDK change without touching the active SDK."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import patch_idf as sdk


class PatchTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.idf = Path(temp.name)
        self.project = self.idf / sdk.PROJECT
        self.project.parent.mkdir(parents=True)
        self.original = f"# local edit\r\n{sdk.ANCHOR}\r\n    endif()\r\n".encode()
        self.project.write_bytes(self.original)
        self.version = self.project.with_name("version.cmake")
        self.version.write_text("set(IDF_VERSION_MAJOR 6)\nset(IDF_VERSION_MINOR 1)\nset(IDF_VERSION_PATCH 1)\n")
        self.stock = self.idf / sdk.STOCK
        self.disabled = self.idf / sdk.DISABLED
        self.stock.mkdir(parents=True)
        for name in ("libpp.a", "libnet80211.a", "libespnow.a"):
            (self.stock / name).write_bytes(name.encode())

    def apply(self, action):
        return sdk.patch(action, self.idf, ROOT / "components")

    def test_round_trip(self):
        self.apply("install")
        self.assertFalse(self.stock.exists())
        self.assertEqual((self.disabled / "libespnow.a").read_bytes(), b"libespnow.a")
        modified = self.project.read_bytes()
        self.apply("install")
        self.assertEqual(self.project.read_bytes(), modified)
        self.project.write_bytes(modified + b"# another edit\r\n")
        self.version.unlink()
        self.apply("remove")
        self.apply("remove")
        self.assertEqual(self.project.read_bytes(), self.original + b"# another edit\r\n")
        self.assertTrue(self.stock.is_dir())
        self.assertFalse(self.disabled.exists())

    def test_conflicts_preserve_both_copies(self):
        self.disabled.mkdir()
        with self.assertRaises(ValueError):
            self.apply("install")
        self.assertEqual(self.project.read_bytes(), self.original)
        self.disabled.rmdir()
        self.apply("install")
        self.stock.mkdir()
        with self.assertRaises(ValueError):
            self.apply("remove")
        self.assertTrue(self.disabled.is_dir())
        self.stock.rmdir()
        damaged = self.project.read_bytes().replace(sdk.END.encode(), b"# edited")
        self.project.write_bytes(damaged)
        with self.assertRaises(ValueError):
            self.apply("remove")
        self.assertEqual(self.project.read_bytes(), damaged)

    def test_missing_linker_fragment(self):
        is_file = Path.is_file
        fragment = ROOT / "components/cedarmac/linker.lf"
        with patch.object(Path, "is_file", lambda p: p != fragment and is_file(p)):
            with self.assertRaisesRegex(ValueError, r"cedarmac/linker\.lf"):
                self.apply("install")
        self.assertTrue(self.stock.is_dir())
        self.assertFalse(self.disabled.exists())
        self.assertEqual(self.project.read_bytes(), self.original)

    def test_sdk_version_and_rollback(self):
        with patch.object(Path, "replace", side_effect=OSError):
            with self.assertRaises(OSError):
                self.apply("install")
        self.version.write_text("set(IDF_VERSION_MAJOR 7)\n")
        with self.assertRaises(ValueError):
            self.apply("install")
        self.assertTrue(self.stock.is_dir())
        self.assertFalse(self.disabled.exists())
        self.assertEqual(self.project.read_bytes(), self.original)


if __name__ == "__main__":
    unittest.main()
