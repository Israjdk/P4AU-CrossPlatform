#!/usr/bin/env python3
"""Tests for local user profile management in the PC launcher (users.txt roundtrip and dashboard edits)."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LAUNCHER_DIR = ROOT / "games" / "p4au" / "launcher"
if str(LAUNCHER_DIR) not in sys.path:
    sys.path.insert(0, str(LAUNCHER_DIR))

import launcher  # noqa: E402


class LauncherUserTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="p4au_launcher_users_")
        self.data = Path(self.tmp.name) / "p4au"
        self.old = (launcher.DATA_ROOT, launcher.CONFIG_PATH, launcher.LOG_PATH)
        launcher.DATA_ROOT = self.data
        launcher.CONFIG_PATH = self.data / "launcher.json"
        launcher.LOG_PATH = self.data / "launcher_install.log"
        self.data.mkdir(parents=True)

    def tearDown(self):
        launcher.DATA_ROOT, launcher.CONFIG_PATH, launcher.LOG_PATH = self.old
        self.tmp.cleanup()

    def test_add_select_delete_local_users(self):
        self.assertEqual(launcher.read_users(), [])
        launcher.add_local_user("Ana")
        line = (self.data / "users.txt").read_text(encoding="utf-8")
        self.assertEqual(line, "4e584855534552310000000000000001 Ana\n")
        launcher.add_local_user("Luis")
        self.assertEqual(launcher.read_users(), ["Ana", "Luis"])
        lines = (self.data / "users.txt").read_text(encoding="utf-8").splitlines()
        self.assertEqual(lines[1], "4e584855534552310000000000000002 Luis")
        with self.assertRaises(ValueError):
            launcher.add_local_user("luis")
        with self.assertRaises(ValueError):
            launcher.add_local_user("   ")
        with self.assertRaises(ValueError):
            launcher.add_local_user("x" * 32)
        # Delete removes the profile and its save folder.
        save_dir = self.data / "user" / "save_4e584855534552310000000000000002"
        save_dir.mkdir(parents=True)
        (save_dir / "save.dat").write_bytes(b"data")
        cfg = {"server": launcher.DEFAULT_SERVER, "nncs1": launcher.DEFAULT_NNCS1,
               "nncs2": launcher.DEFAULT_NNCS2, "user_index": 1, "account": {},
               "local_pid": "1", "last_motd": "", "last_rom": "", "last_keys": ""}
        launcher.save_config(cfg)
        state = launcher.dashboard_delete_user(cfg, 1)
        self.assertEqual(state["users"], ["Ana"])
        self.assertEqual(state["user_index"], 0)
        self.assertFalse(save_dir.exists())
        self.assertIn("user_index", (self.data / "launcher.json").read_text(encoding="utf-8"))

    def test_max_eight_users_and_dashboard_add(self):
        cfg = {"server": launcher.DEFAULT_SERVER, "nncs1": launcher.DEFAULT_NNCS1,
               "nncs2": launcher.DEFAULT_NNCS2, "user_index": 0, "account": {},
               "local_pid": "1", "last_motd": "", "last_rom": "", "last_keys": ""}
        launcher.save_config(cfg)
        for i in range(8):
            launcher.add_local_user(f"Jugador {i + 1}")
        with self.assertRaises(ValueError):
            launcher.add_local_user("Sobran")
        state = launcher.dashboard_delete_user(cfg, 0)
        self.assertEqual(len(state["users"]), 7)
        self.assertEqual(state["max_users"], 8)
        state = launcher.dashboard_add_user(cfg, "Nuevo")
        self.assertEqual(state["users"][-1], "Nuevo")
        self.assertEqual(state["user_index"], 7)


if __name__ == "__main__":
    unittest.main(verbosity=2)
