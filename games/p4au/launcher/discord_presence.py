"""Discord Rich Presence for the Linux launcher (local Discord IPC, no external dependencies).

The launcher stays alive while the game runs, so it polls the private server for the account's current room/ranked
session, reads the runtime's local battle flag (presence_state.txt) and publishes an activity over Discord's IPC
socket. Without an account/updated server it falls back to generic menu/battle states.
"""
from __future__ import annotations

import json
import os
import socket
import struct
import threading
import time
import urllib.request
import uuid
from pathlib import Path

DEFAULT_APP_ID = "1588161717844709531"
APP_LABEL = "P4AU CrossPlatform · Linux"

# P4AU character model-name prefixes (character object +0x14e8, e.g. "bc000_05") -> display names.
CHARACTER_NAMES = {
    "BC": "Yu Narukami",
    "YO": "Yosuke Hanamura",
    "CE": "Chie Satonaka",
    "YU": "Yukiko Amagi",
    "KA": "Kanji Tatsumi",
    "KU": "Teddie",
    "NA": "Naoto Shirogane",
    "MI": "Mitsuru Kirijo",
    "AK": "Akihiko Sanada",
    "AG": "Aigis",
    "EL": "Elizabeth",
    "LA": "Labrys",
    "LS": "Shadow Labrys",
    "YK": "Yukari Takeba",
    "JU": "Junpei Iori",
    "NB": "Sho Minazuki",
    "NO": "Minazuki",
    "RI": "Rise Kujikawa",
    "AM": "Ken Amada",
    "AD": "Tohru Adachi",
    "NX": "Margaret",
    "MR": "Marie",
}


def _loads(raw):
    try:
        return json.loads(raw.decode("utf-8", "replace"))
    except Exception:
        return None


class DiscordIPC:
    def __init__(self, app_id):
        self.app_id = str(app_id or "").strip()
        self.sock = None

    @property
    def connected(self):
        return self.sock is not None

    def _candidate_paths(self):
        paths = []
        override = os.environ.get("NX_DISCORD_IPC") or os.environ.get("DISCORD_IPC_PATH")
        if override:
            paths.append(override)
        xdg = os.environ.get("XDG_RUNTIME_DIR")
        dirs = []
        if xdg:
            dirs.extend([
                xdg,
                os.path.join(xdg, "app", "com.discordapp.Discord"),
                os.path.join(xdg, "snap.discord"),
                os.path.join(xdg, "vesktop"),
                os.path.join(xdg, "discord"),
            ])
        dirs.append(os.environ.get("TMPDIR") or "/tmp")
        seen = set()
        for base in dirs:
            for i in range(10):
                p = os.path.join(base, f"discord-ipc-{i}")
                if p not in seen:
                    seen.add(p)
                    paths.append(p)
        return paths

    def _send(self, opcode, payload):
        raw = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
        self.sock.sendall(struct.pack("<II", opcode, len(raw)) + raw)

    @staticmethod
    def _recv_exact(sock, size):
        chunks = []
        left = size
        while left > 0:
            chunk = sock.recv(left)
            if not chunk:
                raise ConnectionError("discord ipc closed")
            chunks.append(chunk)
            left -= len(chunk)
        return b"".join(chunks)

    def _read(self):
        header = self._recv_exact(self.sock, 8)
        opcode, length = struct.unpack("<II", header)
        body = self._recv_exact(self.sock, length) if length else b""
        return opcode, _loads(body)

    def connect(self):
        if not self.app_id:
            return False
        self.close()
        for path in self._candidate_paths():
            if not os.path.exists(path):
                continue
            sock = None
            try:
                sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                sock.settimeout(2.0)
                sock.connect(path)
                self.sock = sock
                self._send(0, {"v": 1, "client_id": self.app_id})
                self._read()
                return True
            except Exception:
                try:
                    if sock is not None:
                        sock.close()
                except OSError:
                    pass
                self.sock = None
        return False

    def set_activity(self, activity):
        if self.sock is None and not self.connect():
            return False
        payload = {
            "cmd": "SET_ACTIVITY",
            "args": {"pid": os.getpid(), "activity": activity},
            "nonce": uuid.uuid4().hex,
        }
        try:
            self._send(1, payload)
            self._read()
            return True
        except Exception:
            self.close()
            if activity is not None and self.connect():
                try:
                    self._send(1, payload)
                    self._read()
                    return True
                except Exception:
                    self.close()
            return False

    def clear(self):
        if self.sock is None:
            return
        try:
            self._send(1, {
                "cmd": "SET_ACTIVITY",
                "args": {"pid": os.getpid(), "activity": None},
                "nonce": uuid.uuid4().hex,
            })
            try:
                self._read()
            except Exception:
                pass
        except Exception:
            pass
        self.close()

    def close(self):
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None


def character_name(code):
    code = str(code or "").strip().upper()[:2]
    return CHARACTER_NAMES.get(code, "")


MODE_LABELS = {
    "score_attack": "Lluvia de puntos",
    "golden_arena": "Golden Arena",
    "story": "Modo historia",
    "training": "Entrenamiento",
    "arcade": "Arcade",
}


def compose_activity(server_presence, online_battle=False, offline_battle=False, p1_code="", p2_code="",
                     mode=""):
    """Return (details, state) for Discord from the server's session snapshot and the runtime battle flag."""
    sp = server_presence if isinstance(server_presence, dict) else {}
    c1, c2 = character_name(p1_code), character_name(p2_code)
    matchup = f"{c1} vs {c2}" if online_battle and c1 and c2 else ""
    if sp.get("in_session"):
        ranked = bool(sp.get("ranked"))
        opponents = [str(x).strip() for x in (sp.get("opponents") or []) if str(x).strip()]
        names = ", ".join(opponents[:2])
        try:
            count = int(sp.get("participant_count") or 0)
        except (TypeError, ValueError):
            count = 0
        room_name = str(sp.get("room_name") or "").strip()
        if ranked:
            if online_battle:
                if matchup:
                    return matchup, (f"Peleando ranked contra {names}" if names else "Peleando ranked")
                return "Peleando ranked", (f"contra {names}" if names else "contra un rival")
            if count < 2:
                return "Buscando partida ranked", APP_LABEL
            return "En ranked", (f"contra {names}" if names else "esperando rival")
        if online_battle:
            if matchup:
                return matchup, (f"Peleando en sala contra {names}" if names
                                 else (room_name and f"Peleando en sala · {room_name}") or "Peleando en sala")
            return "Peleando en sala", (f"contra {names}" if names else (room_name or "contra un rival"))
        if count > 1:
            return "En sala", (f"con {names}" if names else f"{count} jugadores")
        return "En sala", (room_name if room_name else "esperando jugadores")
    if online_battle:
        if matchup:
            return matchup, "Peleando online"
        return "Peleando online", APP_LABEL
    if offline_battle:
        return "En combate offline", APP_LABEL
    label = MODE_LABELS.get(str(mode or "").strip().lower())
    if label:
        return label, APP_LABEL
    return "En el menú", APP_LABEL


class DiscordPresence:
    def __init__(self, app_id=DEFAULT_APP_ID, server="", token="", data_root="", log=None, interval=3.0,
                 large_image=""):
        self.app_id = str(app_id or os.environ.get("NX_DISCORD_APP_ID") or "").strip()
        self.server = str(server or "").strip()
        self.token = str(token or "").strip()
        self.data_root = Path(data_root) if data_root else None
        self.log = log or (lambda _line: None)
        self.interval = max(1.0, float(interval))
        self.large_image = str(large_image or os.environ.get("NX_DISCORD_LARGE_IMAGE") or "").strip()
        self._ipc = DiscordIPC(self.app_id)
        self._stop = threading.Event()
        self._thread = None
        self._start_ms = int(time.time() * 1000)
        self._last_key = None
        self._connected_logged = False
        self._missing_logged = False
        self._server_presence = None
        self._server_next_try = 0.0

    def start(self):
        if not self.app_id:
            return
        if os.environ.get("NX_DISCORD_PRESENCE", "1") == "0":
            return
        self._thread = threading.Thread(target=self._run, name="discord-presence", daemon=True)
        self._thread.start()

    def stop(self):
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=4.0)
            self._thread = None
        try:
            self._ipc.clear()
        finally:
            self._ipc.close()

    def _read_battle(self):
        if self.data_root is None:
            return False, False, "", "", ""
        path = self.data_root / "presence_state.txt"
        try:
            values = {}
            for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
                if "=" in line:
                    k, v = line.split("=", 1)
                    values[k.strip()] = v.strip()
            return (values.get("online_battle") == "1", values.get("offline_battle") == "1",
                    values.get("p1_code", ""), values.get("p2_code", ""), values.get("mode", ""))
        except Exception:
            return False, False, "", "", ""

    def _fetch_server_presence(self):
        if not self.server or not self.token:
            return None
        server = self.server
        if server.startswith("http://"):
            server = server[7:]
        elif server.startswith("https://"):
            server = server[8:]
        if ":" not in server:
            server += ":8080"
        host, port = server.rsplit(":", 1)
        try:
            port = int(port)
        except ValueError:
            return None
        req = urllib.request.Request(
            f"http://{host}:{port}/api/account/presence",
            headers={"Authorization": f"Bearer {self.token}", "Accept": "application/json"},
            method="GET",
        )
        try:
            with urllib.request.urlopen(req, timeout=1.0) as resp:
                obj = json.loads(resp.read().decode("utf-8", "replace") or "{}")
                return obj if isinstance(obj, dict) and obj.get("ok") else None
        except Exception:
            return None

    def _activity(self, details, state):
        activity = {
            "details": details[:128],
            "state": state[:128],
            "timestamps": {"start": self._start_ms},
            "instance": False,
        }
        if self.large_image:
            activity["assets"] = {"large_image": self.large_image, "large_text": "P4AU CrossPlatform"}
        return activity

    def _run(self):
        try:
            os.nice(10)  # keep presence polling below the game/launcher UI
        except Exception:
            pass
        while not self._stop.is_set():
            online_battle, offline_battle, p1_code, p2_code, mode = self._read_battle()
            now = time.monotonic()
            # During an online fight reuse the cached session: no extra server HTTP traffic while playing.
            if online_battle and self._server_presence is not None:
                server_presence = self._server_presence
            elif now >= self._server_next_try:
                fetched = self._fetch_server_presence()
                if fetched is not None:
                    self._server_presence = fetched
                    self._server_next_try = now + 5.0
                else:
                    self._server_next_try = now + 15.0
                    if not online_battle:
                        self._server_presence = None
                server_presence = self._server_presence
            else:
                server_presence = self._server_presence
            details, state = compose_activity(server_presence, online_battle, offline_battle, p1_code, p2_code,
                                              mode)
            key = (details, state, self.large_image)
            if key != self._last_key or not self._ipc.connected:
                ok = self._ipc.set_activity(self._activity(details, state))
                if ok:
                    if not self._connected_logged:
                        self._connected_logged = True
                        self.log("discord: Rich Presence conectado")
                    self._last_key = key
                else:
                    self._last_key = None
                    if not self._missing_logged:
                        self._missing_logged = True
                        self.log("discord: Rich Presence en espera de Discord de escritorio")
            self._stop.wait(self.interval)
