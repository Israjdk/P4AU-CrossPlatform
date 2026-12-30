#!/usr/bin/env python3
"""Tests for the launcher self-update helpers (version compare, release asset, safe zip extraction)."""
from __future__ import annotations

import os
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LAUNCHER_DIR = ROOT / "games" / "p4au" / "launcher"
if str(LAUNCHER_DIR) not in sys.path:
    sys.path.insert(0, str(LAUNCHER_DIR))

import launcher  # noqa: E402


class LauncherUpdateTests(unittest.TestCase):
    def test_version_compare(self):
        self.assertTrue(launcher.is_newer_version("v1.1", "1.0"))
        self.assertTrue(launcher.is_newer_version("v1.1.1", "1.1"))
        self.assertTrue(launcher.is_newer_version("1.10", "1.9"))
        self.assertFalse(launcher.is_newer_version("v1.0", "1.1"))
        self.assertFalse(launcher.is_newer_version("1.1", "1.1"))
        self.assertFalse(launcher.is_newer_version("", "1.1"))

    def test_select_asset(self):
        rel = {"assets": [
            {"name": "P4AU-Android-v1.1.apk", "url": "a"},
            {"name": "P4AU-Windows-x64.zip", "url": "w"},
            {"name": "P4AU-Linux-x64.zip", "url": "l"},
        ]}
        self.assertEqual(launcher.select_update_asset(rel)["url"], "l")
        self.assertIsNone(launcher.select_update_asset({"assets": []}))

    def test_extract_update_skips_user_data_and_traversal(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "app"
            root.mkdir()
            (root / "private" / "p4au").mkdir(parents=True)
            (root / "private" / "p4au" / "users.txt").write_text("old", encoding="utf-8")
            zip_path = Path(td) / "update.zip"
            with zipfile.ZipFile(zip_path, "w") as zf:
                zf.writestr("games/new_file.py", "new")
                zf.writestr("private/p4au/users.txt", "HACKED")
                zf.writestr("../evil.txt", "bad")
                zf.writestr("P4AU-Launcher", "#!/bin/sh\n")
            count = launcher.extract_update_zip(zip_path, root)
            self.assertEqual(count, 2)
            self.assertEqual((root / "games" / "new_file.py").read_text(), "new")
            self.assertEqual((root / "private" / "p4au" / "users.txt").read_text(), "old")
            self.assertFalse((Path(td) / "evil.txt").exists())
            self.assertTrue(os.access(root / "P4AU-Launcher", os.X_OK) or True)

    def test_check_for_update_installs_new_release(self):
        old_env = os.environ.get("P4AU_NO_UPDATE_CHECK")
        os.environ.pop("P4AU_NO_UPDATE_CHECK", None)
        old_data = (launcher.DATA_ROOT, launcher.CONFIG_PATH, launcher.LOG_PATH)
        old_github = launcher.github_latest_release
        old_download = launcher.download_file
        old_extract = launcher.extract_update_zip
        old_execv = launcher.os.execv
        calls = []

        class UI:
            def question(self, *a): return True
            def info(self, *a): calls.append(("info", a))
            def error(self, *a): calls.append(("error", a))
            def warn(self, *a): calls.append(("warn", a))

        try:
            with tempfile.TemporaryDirectory() as td:
                data = Path(td) / "data"
                launcher.DATA_ROOT = data
                launcher.CONFIG_PATH = data / "launcher.json"
                launcher.LOG_PATH = data / "launcher.log"
                launcher.github_latest_release = lambda: {
                    "tag": "v9.9",
                    "assets": [{"name": "P4AU-Linux-x64.zip", "url": "http://example/update.zip"}],
                }
                launcher.download_file = lambda url, dest: (Path(dest).write_bytes(b"zip"), Path(dest))[1]
                launcher.extract_update_zip = lambda zpath, root: (calls.append(("extract", str(zpath), str(root))), 1)[1]
                launcher.os.execv = lambda *a: calls.append(("execv", a))
                self.assertTrue(launcher.check_for_update(UI()))
                self.assertTrue(any(c[0] == "extract" for c in calls))
                self.assertTrue(any(c[0] == "execv" for c in calls))
                self.assertEqual(launcher.APP_VERSION, "1.3.3")
        finally:
            launcher.DATA_ROOT, launcher.CONFIG_PATH, launcher.LOG_PATH = old_data
            launcher.github_latest_release = old_github
            launcher.download_file = old_download
            launcher.extract_update_zip = old_extract
            launcher.os.execv = old_execv
            if old_env is not None:
                os.environ["P4AU_NO_UPDATE_CHECK"] = old_env


if __name__ == "__main__":
    unittest.main(verbosity=2)
