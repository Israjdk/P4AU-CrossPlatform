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

    def test_rollback_settings_and_env(self):
        cfg = launcher.load_config()
        state = launcher.dashboard_state(cfg)
        self.assertEqual(state["rb_relay"], "189.49.111.202:27016")
        self.assertEqual(state["rb_room"], "sala1")
        self.assertEqual(state["rb_local_pad"], 0)
        state = launcher.dashboard_save_settings(cfg, {"rb_relay": "192.168.1.5:27017", "rb_room": "vs",
                                                       "rb_local_pad": 1})
        self.assertEqual(state["rb_relay"], "192.168.1.5:27017")
        self.assertEqual(state["rb_room"], "vs")
        self.assertEqual(state["rb_local_pad"], 1)
        cfg2 = launcher.load_config()
        self.assertEqual(cfg2["rb_relay"], "192.168.1.5:27017")
        with self.assertRaises(ValueError):
            launcher.dashboard_save_settings(cfg, {"rb_relay": "sin-puerto"})
        # Changing the NEX server keeps a custom relay but updates the derived default.
        cfg3 = launcher.load_config()
        cfg3["rb_relay"] = "189.49.111.202:27016"
        state = launcher.dashboard_save_settings(cfg3, {"server": "10.0.0.2:8080"})
        self.assertEqual(state["rb_relay"], "10.0.0.2:27016")

        # play_game('host') exports the rollback variables and strips inherited ones on a normal launch.
        rom = self.data / "rom.nsp"
        upd = self.data / "upd.nsp"
        keys = self.data / "prod.keys"
        for p in (rom, upd, keys):
            p.write_bytes(b"x")
        exe = self.data / "build" / "p4au"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(b"")
        cfg3 = launcher.load_config()
        cfg3.update({"last_rom": str(rom), "last_update": str(upd), "last_keys": str(keys),
                     "rb_relay": "10.0.0.2:27016", "rb_room": "vs", "rb_local_pad": 1})
        captured = []

        class FakeProc:
            def wait(self):
                return 0

        old = (launcher.GAME_EXE, launcher.subprocess.Popen, launcher.os.environ.copy)
        launcher.GAME_EXE = exe
        launcher.subprocess.Popen = lambda cmd, env=None, **kw: (captured.append(env), FakeProc())[1]
        try:
            class DummyUI:
                def error(self, *a):
                    raise AssertionError(a)

            import os as real_os
            real_os.environ["NX_NET_HOST"] = "old"
            launcher.play_game(DummyUI(), cfg3, "client")
            env = captured[-1]
            self.assertEqual(env["NX_NET_RELAY"], "10.0.0.2:27016")
            self.assertEqual(env["NX_NET_ROOM"], "vs")
            self.assertEqual(env["NX_NET_JOIN"], "1")
            self.assertEqual(env["NX_NET_LOCAL_PAD"], "1")
            self.assertNotIn("NX_NET_HOST", env)
            launcher.play_game(DummyUI(), cfg3)
            env = captured[-1]
            for k in ("NX_NET_HOST", "NX_NET_JOIN", "NX_NET_RELAY", "NX_NET_ROOM", "NX_NET_LOCAL_PAD"):
                self.assertNotIn(k, env)
        finally:
            real_os.environ.pop("NX_NET_HOST", None)
            launcher.GAME_EXE, launcher.subprocess.Popen = old[0], old[1]


if __name__ == "__main__":
    unittest.main(verbosity=2)
