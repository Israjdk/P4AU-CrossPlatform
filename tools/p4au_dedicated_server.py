#!/usr/bin/env python3
"""P4AU dedicated private server for Linux with a web admin interface.

Runs the NEX protocol server from tools/online_server.py plus a browser dashboard (default
http://127.0.0.1:8081) to watch players/rooms/logs, manage accounts and bans, browse rankings,
edit community settings, close rooms and manage DataStore objects. The game-side protocol server
listens on --nex-port (default 8080) and the UDP NNCS/NAT-traversal ports. Persistent data
(accounts, DataStore, rankings, referee stats, audit) lives in SQLite (database_file).

Usage (from the repository root):
    private/venv/bin/python tools/p4au_dedicated_server.py
    private/venv/bin/python tools/p4au_dedicated_server.py --config private/p4au/dedicated_server.json
    private/venv/bin/python tools/p4au_dedicated_server.py --check-config
    private/venv/bin/python tools/p4au_dedicated_server.py --print-firewall

For a community server exposed outside localhost, set admin_password (stored as PBKDF2) and/or
keep admin_bind on 127.0.0.1 and reach it through an SSH tunnel / Cloudflare Access.
"""
import argparse
import base64
import heapq
import hmac
import json
import os
import random
import re
import select
import signal
import socket
import struct
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse, parse_qs

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import online_server as srv  # noqa: E402
from p4au_store import StoreError, hash_password, verify_password  # noqa: E402

DEFAULT_CONFIG = {
    "server_name": "P4AU Community Server",
    "motd": "Bienvenido al servidor privado de la comunidad. Entra en RED > Combate contra jugador.",
    "public_address": "127.0.0.1",
    "nex_port": 8080,
    "nncs_ips": ["127.0.0.1", "127.0.0.2"],
    "udp_dummy_ip": "127.0.0.1",
    "udp_bind_address": "",
    "datastore_dir": "private/p4au/online_datastore",
    "database_file": "private/p4au/dedicated.db",
    "log_file": "private/p4au/dedicated_server.log",
    "max_players": 100,
    "max_rooms": 100,
    "allow_new_rooms": True,
    "require_accounts": False,
    "max_datastore_object_bytes": 16 * 1024 * 1024,
    "max_datastore_objects": 2000,
    "max_connections_per_ip": 32,
    "banned_pids": [],
    "nat_endpoints": {},
    "probe_station_public": False,
    "admin_bind": "127.0.0.1",
    "admin_port": 8081,
    "admin_password": "",
    "admin_password_hash": "",
    # Private rollback netplay relay (runtime/src/netplay/relay_proto.h, tools/netplay_relay): pairs host/client
    # by room and forwards their UDP packets. Optional latency/jitter are for local testing.
    "relay_enabled": True,
    "relay_bind": "0.0.0.0",
    "relay_port": 27016,
    "relay_latency_ms": 0,
    "relay_jitter_ms": 0,
}

MUTABLE_KEYS = (
    "server_name", "motd", "max_players", "max_rooms", "allow_new_rooms", "require_accounts",
    "max_datastore_object_bytes", "max_datastore_objects", "max_connections_per_ip",
    "relay_enabled", "relay_bind", "relay_port", "relay_latency_ms", "relay_jitter_ms",
)
INT_KEYS = ("nex_port", "max_players", "max_rooms", "admin_port", "max_datastore_object_bytes",
            "max_datastore_objects", "max_connections_per_ip", "relay_port", "relay_latency_ms",
            "relay_jitter_ms")
CFG_LOCK = threading.Lock()
CFG = dict(DEFAULT_CONFIG)
CONFIG_PATH = Path("private/p4au/dedicated_server.json")
STARTED_AT = time.time()
AUTH_FAILS = {}
AUTH_LOCK = threading.Lock()


def log_admin(msg, actor="admin", action=None, target="", details=""):
    srv.emit(f"{srv.now()} ADMIN {msg}")
    if action:
        try:
            srv.ensure_store().audit(actor, action, target, details or msg)
        except Exception:
            pass


def _write_config_file(path, cfg):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    tmp.write_text(json.dumps(cfg, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    try:
        os.chmod(tmp, 0o600)
    except OSError:
        pass
    tmp.replace(path)


def save_config():
    with CFG_LOCK:
        snap = dict(CFG)
    _write_config_file(CONFIG_PATH, snap)


def apply_runtime_config():
    with CFG_LOCK:
        cfg = dict(CFG)
    srv.SERVER_CONFIG.update({
        "server_name": cfg["server_name"],
        "motd": cfg["motd"],
        "nncs_ips": list(cfg["nncs_ips"]),
        "udp_dummy_ip": cfg["udp_dummy_ip"],
        "udp_bind_address": cfg.get("udp_bind_address", ""),
        "max_players": cfg["max_players"],
        "max_rooms": cfg["max_rooms"],
        "allow_new_rooms": bool(cfg["allow_new_rooms"]),
        "require_accounts": bool(cfg.get("require_accounts", False)),
        "max_datastore_object_bytes": int(cfg.get("max_datastore_object_bytes", 16 * 1024 * 1024)),
        "max_datastore_objects": int(cfg.get("max_datastore_objects", 2000)),
        "max_connections_per_ip": int(cfg.get("max_connections_per_ip", 32)),
        "banned_pids": list(cfg["banned_pids"]),
        "nat_endpoints": dict(cfg.get("nat_endpoints") or {}),
        "probe_station_public": bool(cfg.get("probe_station_public", False)),
        "nex_port": cfg["nex_port"],
        "public_address": cfg["public_address"],
        "database_file": cfg.get("database_file", "private/p4au/dedicated.db"),
        "datastore_dir": cfg.get("datastore_dir", "private/p4au/online_datastore"),
    })


def load_config(path, overrides):
    cfg = dict(DEFAULT_CONFIG)
    if path.exists():
        if not path.is_file():
            raise SystemExit(f"ERROR: {path} no es un archivo")
        try:
            raw = path.read_text(encoding="utf-8")
        except Exception as e:
            raise SystemExit(f"ERROR: no se pudo leer {path}: {e}\n"
                             f"Revisa el propietario/permisos (debe poder leerlo el usuario del servicio, "
                             f"p. ej. chown p4au:p4au {path} y chmod 600 {path}); no se tocó el archivo.")
        try:
            data = json.loads(raw)
        except Exception as e:
            raise SystemExit(f"ERROR: JSON inválido en {path}: {e}\nNo se tocó el archivo.")
        if isinstance(data, dict):
            for k, v in data.items():
                if k in DEFAULT_CONFIG:
                    cfg[k] = v
    for k, v in overrides.items():
        if v is not None:
            cfg[k] = v
    for key in INT_KEYS:
        try:
            cfg[key] = int(cfg[key])
        except (TypeError, ValueError):
            cfg[key] = int(DEFAULT_CONFIG[key])
    for key in ("max_players", "max_rooms", "max_datastore_object_bytes",
                "max_datastore_objects", "max_connections_per_ip"):
        if cfg[key] < 0:
            cfg[key] = 0
    cfg["allow_new_rooms"] = bool(cfg["allow_new_rooms"])
    cfg["require_accounts"] = bool(cfg.get("require_accounts", False))
    cfg["relay_enabled"] = bool(cfg.get("relay_enabled", True))
    cfg["relay_bind"] = str(cfg.get("relay_bind", "0.0.0.0") or "0.0.0.0")
    for key in ("relay_latency_ms", "relay_jitter_ms"):
        if cfg[key] < 0:
            cfg[key] = 0
    if not isinstance(cfg.get("nncs_ips"), list) or len(cfg["nncs_ips"]) < 2:
        cfg["nncs_ips"] = list(DEFAULT_CONFIG["nncs_ips"])
    cfg["nncs_ips"] = [str(x) for x in cfg["nncs_ips"][:2]]
    if not isinstance(cfg.get("banned_pids"), list):
        cfg["banned_pids"] = []
    cfg["banned_pids"] = sorted({int(x) for x in cfg["banned_pids"] if str(x).lstrip("-").isdigit()})
    if not isinstance(cfg.get("nat_endpoints"), dict):
        cfg["nat_endpoints"] = {}
    cfg["admin_password"] = str(cfg.get("admin_password", "") or "")
    cfg["admin_password_hash"] = str(cfg.get("admin_password_hash", "") or "")
    # Reading/validating never rewrites the file: --check-config must not change ownership/permissions, and an
    # unreadable/invalid config must never be replaced by defaults.
    return cfg


def _check_admin_password(pw):
    with CFG_LOCK:
        plain = str(CFG.get("admin_password", "") or "")
        hashed = str(CFG.get("admin_password_hash", "") or "")
    if not plain and not hashed:
        return True
    supplied = pw or ""
    if hashed:
        return verify_password(supplied, hashed)
    return hmac.compare_digest(supplied, plain)


def _decode_app_name(data):
    if not data:
        return ""
    if isinstance(data, str):
        return data[:60]
    if isinstance(data, (bytes, bytearray)):
        raw = bytes(data)
        # Session application_data embeds UTF-16BE names (e.g. "I\0s\0r\0a\0d\0m\0c\0")
        for enc in ("utf-16-be", "utf-16-le", "utf-8", "latin1"):
            try:
                text = raw.decode(enc, errors="ignore")
            except Exception:
                continue
            runs = re.findall(r"[A-Za-z0-9ÁÉÍÓÚáéíóúÑñÜü][A-Za-z0-9ÁÉÍÓÚáéíóúÑñÜü _.\-]{1,48}", text)
            if runs:
                return max(runs, key=len).strip()
    return ""


def _safe_attr(obj, name, default=""):
    try:
        val = getattr(obj, name, default)
        if isinstance(val, (bytes, bytearray)):
            return bytes(val[:64]).hex()
        if isinstance(val, (str, int, float, bool)) or val is None:
            return val
        return str(val)
    except Exception:
        return default


def _account_names():
    try:
        store = srv.ensure_store()
        return {int(a["pid"]): a for a in store.list_accounts(100000)}
    except Exception:
        return {}


def snapshot_rooms(public=False):
    with srv.LOCK:
        sessions = list(srv.MATCH_SESSIONS.items())
        participants = {gid: list(srv.MATCH_PARTICIPANTS.get(gid, [])) for gid, _ in sessions}
        conns = {pid: c for pid, c in srv.CONNECTIONS.items()}
    accounts = _account_names()
    rooms = []
    for gid, sess in sessions:
        parts = participants.get(gid, [])
        app_raw = getattr(sess, "application_data", b"") or b""
        app_name = _decode_app_name(app_raw)
        description = _safe_attr(sess, "description", "")
        name = app_name or description or f"Sala {gid}"
        if app_name and not app_name.lower().startswith("sala"):
            name = f"Sala {app_name}"
        owner = _safe_attr(sess, "owner", 0)
        item = {
            "gid": gid,
            "name": name,
            "description": description,
            "owner": owner,
            "host": _safe_attr(sess, "host", 0),
            "participants": parts,
            "num_participants": len(parts),
            "max_participants": _safe_attr(sess, "max_participants", 0),
            "min_participants": _safe_attr(sess, "min_participants", 0),
            "game_mode": _safe_attr(sess, "game_mode", 0),
            "attribs": list(getattr(sess, "attribs", []) or []),
            "open_participation": bool(getattr(sess, "open_participation", False)),
            "application_data_len": len(app_raw) if isinstance(app_raw, (bytes, bytearray)) else len(str(app_raw)),
            "started_time": _safe_attr(sess, "started_time", ""),
        }
        if not public:
            item["owner_name"] = (accounts.get(int(owner)) or {}).get("nickname", "") if str(owner).lstrip("-").isdigit() else ""
            item["participants_detail"] = [
                {
                    "pid": pid,
                    "online": pid in conns,
                    "rvcid": getattr(conns.get(pid), "connection_id", None) if pid in conns else None,
                    "nickname": (accounts.get(int(pid)) or {}).get("nickname", "") if str(pid).lstrip("-").isdigit() else "",
                    "username": (accounts.get(int(pid)) or {}).get("username", "") if str(pid).lstrip("-").isdigit() else "",
                }
                for pid in parts
            ]
        rooms.append(item)
    rooms.sort(key=lambda r: r["gid"])
    return rooms


def snapshot_players():
    with srv.LOCK:
        conns = list(srv.CONNECTIONS.items())
        room_parts = {gid: list(parts) for gid, parts in srv.MATCH_PARTICIPANTS.items()}
    accounts = _account_names()
    try:
        store = srv.ensure_store()
        bans = {int(b["pid"]): b for b in store.list_bans()}
    except Exception:
        bans = {}
    with CFG_LOCK:
        legacy_bans = set(int(x) for x in CFG.get("banned_pids", []))
    now_m = time.time()
    players = []
    for pid, conn in conns:
        rooms = [gid for gid, parts in room_parts.items() if pid in parts]
        connected = getattr(conn, "secure_connected_at", None) or getattr(conn, "connected_at", now_m)
        ban = bans.get(int(pid))
        banned = bool(ban) or int(pid) in legacy_bans
        acct = accounts.get(int(pid)) or {}
        players.append({
            "pid": pid,
            "username": acct.get("username", ""),
            "nickname": acct.get("nickname", ""),
            "rvcid": getattr(conn, "connection_id", None),
            "peer": f"{getattr(conn, 'peer_ip', '?')}:{getattr(conn, 'peer_port', 0)}",
            "public_endpoint": (
                f"{conn.public_ip}:{conn.public_port}"
                if getattr(conn, "public_ip", None) and getattr(conn, "public_port", None)
                else None
            ),
            "natm": getattr(conn, "natm", 0),
            "natf": getattr(conn, "natf", 0),
            "connected_at": connected,
            "online_seconds": max(0, int(now_m - connected)),
            "rooms": sorted(rooms),
            "banned": banned,
            "ban_reason": (ban or {}).get("reason", ""),
            "ban_expires_at": (ban or {}).get("expires_at"),
        })
    players.sort(key=lambda p: p["pid"])
    return players


def overview_data():
    with CFG_LOCK:
        cfg = dict(CFG)
    players = snapshot_players()
    rooms = snapshot_rooms()
    with srv.LOCK:
        datastore_count = len(srv.DATASTORE_META)
        log_count = len(srv.LOG_LINES)
        pending = len(srv.NAT_PENDING_ENDPOINTS)
    stats = srv.stats_snapshot()
    try:
        store = srv.ensure_store()
        accounts = len(store.list_accounts(100000))
        bans = len(store.list_bans())
        ds_stats = store.datastore_stats()
    except Exception:
        accounts = bans = 0
        ds_stats = {"objects": datastore_count, "bytes": 0}
    return {
        "ok": True,
        "server": {
            "name": cfg["server_name"],
            "motd": cfg["motd"],
            "version": "p4au-dedicated 2.0",
            "uptime_seconds": max(0, int(time.time() - STARTED_AT)),
            "protocol_started_at": srv.SERVER_STARTED_AT,
            "public_address": cfg["public_address"],
            "nex_port": cfg["nex_port"],
            "nncs_ips": list(cfg["nncs_ips"]),
            "udp_ports": [10025, 10125, 33334, 33335],
            "admin_bind": cfg["admin_bind"],
            "admin_port": cfg["admin_port"],
            "log_file": cfg["log_file"],
            "datastore_dir": cfg["datastore_dir"],
            "database_file": cfg.get("database_file", ""),
            "password_set": bool(cfg.get("admin_password_hash") or cfg.get("admin_password")),
            "require_accounts": bool(cfg.get("require_accounts", False)),
            "relay": {
                "enabled": bool(cfg.get("relay_enabled", True)),
                "bind": cfg.get("relay_bind", "0.0.0.0"),
                "port": int(cfg.get("relay_port", 27016)),
                "address": f"{cfg['public_address']}:{int(cfg.get('relay_port', 27016))}",
                "latency_ms": int(cfg.get("relay_latency_ms", 0)),
                "jitter_ms": int(cfg.get("relay_jitter_ms", 0)),
            },
        },
        "settings": {
            "server_name": cfg["server_name"],
            "motd": cfg["motd"],
            "max_players": cfg["max_players"],
            "max_rooms": cfg["max_rooms"],
            "allow_new_rooms": bool(cfg["allow_new_rooms"]),
            "require_accounts": bool(cfg.get("require_accounts", False)),
            "max_datastore_object_bytes": cfg.get("max_datastore_object_bytes", 0),
            "max_datastore_objects": cfg.get("max_datastore_objects", 0),
            "max_connections_per_ip": cfg.get("max_connections_per_ip", 0),
            "banned_pids": list(cfg["banned_pids"]),
            "relay_enabled": bool(cfg.get("relay_enabled", True)),
            "relay_bind": cfg.get("relay_bind", "0.0.0.0"),
            "relay_port": int(cfg.get("relay_port", 27016)),
            "relay_latency_ms": int(cfg.get("relay_latency_ms", 0)),
            "relay_jitter_ms": int(cfg.get("relay_jitter_ms", 0)),
        },
        "stats": {
            "players": len(players),
            "rooms": len(rooms),
            "datastore_objects": datastore_count,
            "datastore_bytes": ds_stats.get("bytes", 0),
            "accounts": accounts,
            "bans": bans,
            "log_lines": log_count,
            "nat_pending_endpoints": pending,
            "unhandled_rmc": stats.get("rmc_unhandled", {}),
            "tcp_connections_total": stats.get("tcp_connections_total", 0),
            "tcp_connections_active": stats.get("tcp_connections_active", 0),
            "rmc_requests": stats.get("rmc_requests", 0),
            "rmc_errors": stats.get("rmc_errors", 0),
            "auth_ok": stats.get("auth_ok", 0),
            "auth_rejected": stats.get("auth_rejected", 0),
            "rooms_created": stats.get("rooms_created", 0),
            "rooms_joined": stats.get("rooms_joined", 0),
            "referee_rounds_started": stats.get("referee_rounds_started", 0),
            "referee_rounds_ended": stats.get("referee_rounds_ended", 0),
            "datastore_uploads": stats.get("datastore_uploads", 0),
            "datastore_downloads": stats.get("datastore_downloads", 0),
            "account_registrations": stats.get("account_registrations", 0),
            "account_logins": stats.get("account_logins", 0),
        },
        "editable_keys": list(MUTABLE_KEYS),
        "restart_required_keys": [
            "public_address", "nex_port", "nncs_ips", "udp_dummy_ip", "udp_bind_address",
            "datastore_dir", "database_file", "log_file", "admin_bind", "admin_port",
        ],
    }


def community_data():
    with CFG_LOCK:
        cfg = dict(CFG)
    rooms = snapshot_rooms(public=True)
    public_rooms = [
        {
            "gid": r["gid"],
            "name": r["name"],
            "description": r["description"],
            "num_participants": r["num_participants"],
            "max_participants": r["max_participants"],
            "game_mode": r["game_mode"],
            "open_participation": r["open_participation"],
        }
        for r in rooms if r.get("open_participation")
    ]
    with srv.LOCK:
        players_online = len(srv.CONNECTIONS)
        rooms_online = len(srv.MATCH_SESSIONS)
    return {
        "ok": True,
        "name": cfg["server_name"],
        "motd": cfg["motd"],
        "version": "p4au-dedicated 2.0",
        "uptime_seconds": max(0, int(time.time() - STARTED_AT)),
        "players_online": players_online,
        "rooms_online": rooms_online,
        "public_rooms": public_rooms,
        "public_address": cfg["public_address"],
        "relay_address": (f"{cfg['public_address']}:{int(cfg.get('relay_port', 27016))}"
                          if cfg.get("relay_enabled", True) else ""),
        "nex_port": cfg["nex_port"],
        "nncs_ips": list(cfg["nncs_ips"]),
        "udp_ports": [10025, 10125, 33334, 33335],
        "accounts_enabled": True,
        "require_accounts": bool(cfg.get("require_accounts", False)),
    }


class AdminHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


class AdminHandler(BaseHTTPRequestHandler):
    server_version = "P4AUDedicated/2.0"

    def log_message(self, fmt, *args):
        return  # keep the protocol log clean; admin actions are logged via ADMIN lines

    def _client_ip(self):
        return self.client_address[0] if self.client_address else "?"

    def _password_ok(self, supplied):
        return _check_admin_password(supplied)

    def _authorized(self):
        with CFG_LOCK:
            need_auth = bool(CFG.get("admin_password_hash") or CFG.get("admin_password"))
        if not need_auth:
            return True
        hdr = self.headers.get("Authorization", "")
        if not hdr.startswith("Basic "):
            return False
        try:
            raw = base64.b64decode(hdr[6:].strip()).decode("utf-8", errors="replace")
            user, _, supplied = raw.partition(":")
            return user in ("admin", "") and self._password_ok(supplied)
        except Exception:
            return False

    def _rate_limited(self):
        ip = self._client_ip()
        now = time.time()
        with AUTH_LOCK:
            items = [t for t in AUTH_FAILS.get(ip, []) if now - t < 60.0]
            AUTH_FAILS[ip] = items
            return len(items) >= 10

    def _record_auth_failure(self):
        ip = self._client_ip()
        now = time.time()
        with AUTH_LOCK:
            items = [t for t in AUTH_FAILS.get(ip, []) if now - t < 60.0]
            items.append(now)
            AUTH_FAILS[ip] = items

    def _reset_auth_failures(self):
        with AUTH_LOCK:
            AUTH_FAILS.pop(self._client_ip(), None)

    def _require_auth(self):
        if self._authorized():
            self._reset_auth_failures()
            return True
        if self._rate_limited():
            self._json({"ok": False, "error": "demasiados intentos; espera un minuto"}, 429)
            return False
        self._record_auth_failure()
        body = b'{"ok":false,"error":"unauthorized"}'
        self.send_response(401)
        self.send_header("WWW-Authenticate", 'Basic realm="P4AU Dedicated Server"')
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(body)
        return False

    def _check_origin(self):
        origin = self.headers.get("Origin", "")
        if not origin:
            return True
        try:
            o = urlparse(origin)
            host = self.headers.get("Host", "")
            return o.netloc == host
        except Exception:
            return False

    def _send_headers(self, status, content_type, length, extra=None):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(length))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Referrer-Policy", "same-origin")
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()

    def _json(self, obj, status=200):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self._send_headers(status, "application/json; charset=utf-8", len(body))
        self.wfile.write(body)

    def _text(self, text, status=200, content_type="text/plain; charset=utf-8"):
        body = text.encode("utf-8")
        self._send_headers(status, content_type, len(body))
        self.wfile.write(body)

    def _html(self, file_name="dedicated_ui.html"):
        try:
            body = (HERE / file_name).read_bytes()
        except OSError as e:
            body = f"<h1>Error cargando {file_name}</h1><pre>{e}</pre>".encode("utf-8")
        self._send_headers(200, "text/html; charset=utf-8", len(body), {
            "Content-Security-Policy": "default-src 'self'; style-src 'self' 'unsafe-inline'; "
                                       "script-src 'self' 'unsafe-inline'; connect-src 'self'",
        })
        self.wfile.write(body)

    def _read_json(self):
        try:
            n = int(self.headers.get("Content-Length", "0") or "0")
        except ValueError:
            n = 0
        if n < 0 or n > 1024 * 1024:
            raise ValueError("body too large")
        raw = self.rfile.read(n) if n else b"{}"
        data = json.loads(raw.decode("utf-8") or "{}")
        if not isinstance(data, dict):
            raise ValueError("JSON object expected")
        return data

    def do_GET(self):
        parsed = urlparse(self.path)
        path = parsed.path
        qs = parse_qs(parsed.query)
        if path in ("/", "/index.html"):
            return self._html("dedicated_ui.html")
        if path in ("/status", "/public", "/status.html"):
            return self._html("public_status.html")
        if path == "/api/health":
            try:
                ds = srv.ensure_store().datastore_stats()
                db_ok = True
            except Exception:
                ds = {"objects": 0, "bytes": 0}
                db_ok = False
            with srv.LOCK:
                players = len(srv.CONNECTIONS)
                rooms = len(srv.MATCH_SESSIONS)
            return self._json({
                "ok": db_ok, "service": "p4au-dedicated", "version": "2.0",
                "uptime_seconds": int(time.time() - STARTED_AT),
                "players_online": players, "rooms_online": rooms,
                "datastore_objects": ds.get("objects", 0),
            })
        if path == "/api/community":
            return self._json(community_data())
        if not self._require_auth():
            return
        try:
            if path == "/api/overview":
                return self._json(overview_data())
            if path == "/api/players":
                return self._json({"ok": True, "players": snapshot_players()})
            if path == "/api/rooms":
                return self._json({"ok": True, "rooms": snapshot_rooms()})
            if path == "/api/logs":
                try:
                    limit = max(1, min(2000, int((qs.get("limit") or ["300"])[0])))
                except ValueError:
                    limit = 300
                needle = (qs.get("q") or [""])[0].strip().lower()
                with srv.LOCK:
                    lines = list(srv.LOG_LINES)
                if needle:
                    lines = [line for line in lines if needle in line.lower()]
                total = len(lines)
                return self._json({"ok": True, "total": total, "lines": lines[-limit:]})
            if path == "/api/datastore":
                with srv.LOCK:
                    meta = {str(k): dict(v) for k, v in srv.DATASTORE_META.items()}
                    sizes = {str(k): len(v) for k, v in srv.DATASTORE.items()}
                items = []
                for sid, m in meta.items():
                    m["id"] = int(sid)
                    m["size"] = sizes.get(sid, m.get("size", 0))
                    items.append(m)
                items.sort(key=lambda x: x["id"])
                return self._json({"ok": True, "objects": items})
            if path == "/api/config":
                with CFG_LOCK:
                    cfg = dict(CFG)
                safe = {k: v for k, v in cfg.items() if k not in ("admin_password", "admin_password_hash")}
                safe["password_set"] = bool(cfg.get("admin_password_hash") or cfg.get("admin_password"))
                return self._json({"ok": True, "config": safe, "editable_keys": list(MUTABLE_KEYS)})
            if path == "/api/accounts":
                store = srv.ensure_store()
                accounts = store.list_accounts(1000)
                with srv.LOCK:
                    online = set(srv.CONNECTIONS.keys())
                    room_map = {pid: gid for gid, parts in srv.MATCH_PARTICIPANTS.items() for pid in parts}
                for a in accounts:
                    a["online"] = int(a["pid"]) in online
                    a["room"] = room_map.get(int(a["pid"]))
                return self._json({"ok": True, "accounts": accounts})
            if path == "/api/bans":
                store = srv.ensure_store()
                accounts = {int(a["pid"]): a for a in store.list_accounts(100000)}
                bans = []
                for b in store.list_bans():
                    b = dict(b)
                    acct = accounts.get(int(b["pid"])) or {}
                    b["username"] = acct.get("username", "")
                    b["nickname"] = acct.get("nickname", "")
                    bans.append(b)
                return self._json({"ok": True, "bans": bans})
            if path in ("/api/rankings", "/api/referee"):
                store = srv.ensure_store()
                return self._json({
                    "ok": True,
                    "scores": store.ranking_all_scores(500),
                    "referee_stats": store.referee_all_stats(500),
                    "matches": store.referee_matches(100),
                })
            if path == "/api/audit":
                try:
                    limit = max(1, min(1000, int((qs.get("limit") or ["200"])[0])))
                except ValueError:
                    limit = 200
                search = (qs.get("q") or [""])[0].strip()
                return self._json({"ok": True, "entries": srv.ensure_store().list_audit(limit, search)})
            if path == "/api/metrics":
                return self._text(srv.metrics_text(), content_type="text/plain; version=0.0.4; charset=utf-8")
            return self._json({"ok": False, "error": "not found"}, 404)
        except Exception as e:
            return self._json({"ok": False, "error": str(e)}, 500)

    def do_POST(self):
        path = urlparse(self.path).path
        if not self._require_auth():
            return
        if not self._check_origin():
            return self._json({"ok": False, "error": "origen no permitido"}, 403)
        try:
            body = self._read_json()
        except Exception as e:
            return self._json({"ok": False, "error": f"invalid JSON: {e}"}, 400)
        actor = f"admin@{self._client_ip()}"
        try:
            if path == "/api/config":
                with CFG_LOCK:
                    cfg = dict(CFG)
                    for key in MUTABLE_KEYS:
                        if key not in body:
                            continue
                        val = body[key]
                        if key in ("max_players", "max_rooms", "max_datastore_object_bytes",
                                   "max_datastore_objects", "max_connections_per_ip"):
                            val = max(0, int(val))
                        elif key in ("relay_latency_ms", "relay_jitter_ms"):
                            val = max(0, int(val))
                        elif key == "relay_port":
                            val = int(val)
                            if not (1 <= val <= 65535):
                                raise ValueError("relay_port inválido (1..65535)")
                        elif key in ("allow_new_rooms", "require_accounts", "relay_enabled"):
                            val = bool(val)
                        else:
                            val = str(val)
                        cfg[key] = val
                    if body.get("new_password"):
                        pwd = str(body["new_password"])
                        if len(pwd) < 6:
                            return self._json({"ok": False, "error": "la contraseña admin debe tener al menos 6 caracteres"}, 400)
                        cfg["admin_password_hash"] = hash_password(pwd)
                        cfg["admin_password"] = ""
                    if body.get("clear_password"):
                        cfg["admin_password"] = ""
                        cfg["admin_password_hash"] = ""
                    CFG.clear()
                    CFG.update(cfg)
                apply_runtime_config()
                save_config()
                log_admin(f"config updated (new_rooms={CFG['allow_new_rooms']} max_rooms={CFG['max_rooms']} "
                          f"max_players={CFG['max_players']} require_accounts={CFG.get('require_accounts')})",
                          actor=actor, action="config_update", target="config")
                return self._json({"ok": True})

            if path in ("/api/kick", "/api/ban", "/api/unban"):
                try:
                    pid = int(body.get("pid"))
                except (TypeError, ValueError):
                    return self._json({"ok": False, "error": "pid inválido"}, 400)
                if path == "/api/ban":
                    reason = str(body.get("reason", "") or "")[:200]
                    minutes = body.get("duration_minutes")
                    expires_at = None
                    if minutes not in (None, "", 0, "0"):
                        try:
                            minutes = max(1, min(525600, int(minutes)))
                            expires_at = time.time() + minutes * 60
                        except (TypeError, ValueError):
                            expires_at = None
                    store = srv.ensure_store()
                    store.add_ban(pid, reason, expires_at, actor)
                    with CFG_LOCK:
                        banned = set(int(x) for x in CFG.get("banned_pids", []))
                        banned.add(pid)
                        CFG["banned_pids"] = sorted(banned)
                    apply_runtime_config()
                    save_config()
                elif path == "/api/unban":
                    srv.ensure_store().remove_ban(pid)
                    with CFG_LOCK:
                        banned = set(int(x) for x in CFG.get("banned_pids", []))
                        banned.discard(pid)
                        CFG["banned_pids"] = sorted(banned)
                    apply_runtime_config()
                    save_config()
                conn = None
                with srv.LOCK:
                    conn = srv.CONNECTIONS.get(pid)
                if conn is not None:
                    conn.close_connection()
                log_admin(f"{path.split('/')[-1]} pid={pid}", actor=actor,
                          action=path.split("/")[-1], target=str(pid),
                          details=str(body.get("reason", "") or ""))
                return self._json({"ok": True})

            if path == "/api/accounts/create":
                store = srv.ensure_store()
                try:
                    acct = store.create_account(
                        str(body.get("username", "")), str(body.get("password", "")),
                        body.get("nickname"), body.get("pid"),
                    )
                except StoreError as e:
                    return self._json({"ok": False, "error": str(e)}, 400)
                log_admin(f"account create pid={acct['pid']} username={acct['username']}",
                          actor=actor, action="account_create", target=str(acct["pid"]), details=acct["username"])
                return self._json({"ok": True, "account": {k: acct[k] for k in ("pid", "username", "nickname")}})

            if path == "/api/accounts/delete":
                try:
                    pid = int(body.get("pid"))
                except (TypeError, ValueError):
                    return self._json({"ok": False, "error": "pid inválido"}, 400)
                store = srv.ensure_store()
                ok = store.delete_account(pid)
                with srv.LOCK:
                    conn = srv.CONNECTIONS.get(pid)
                if conn:
                    conn.close_connection()
                log_admin(f"account delete pid={pid}", actor=actor, action="account_delete", target=str(pid))
                return self._json({"ok": ok, "error": None if ok else "cuenta no encontrada"}, 200 if ok else 404)

            if path == "/api/accounts/password":
                try:
                    pid = int(body.get("pid"))
                    pwd = str(body.get("password", ""))
                    ok = srv.ensure_store().set_account_password(pid, pwd)
                except (TypeError, ValueError, StoreError) as e:
                    return self._json({"ok": False, "error": str(e)}, 400)
                log_admin(f"account password reset pid={pid}", actor=actor, action="account_password", target=str(pid))
                return self._json({"ok": ok}, 200 if ok else 404)

            if path == "/api/accounts/update":
                try:
                    pid = int(body.get("pid"))
                    ok = srv.ensure_store().update_account(pid, nickname=body.get("nickname"), notes=body.get("notes"))
                except (TypeError, ValueError, StoreError) as e:
                    return self._json({"ok": False, "error": str(e)}, 400)
                log_admin(f"account update pid={pid}", actor=actor, action="account_update", target=str(pid))
                return self._json({"ok": ok}, 200 if ok else 404)

            if path == "/api/rooms/close":
                try:
                    gid = int(body.get("gid"))
                except (TypeError, ValueError):
                    return self._json({"ok": False, "error": "gid inválido"}, 400)
                with srv.LOCK:
                    sess = srv.MATCH_SESSIONS.pop(gid, None)
                    parts = list(srv.MATCH_PARTICIPANTS.pop(gid, []))
                if sess is None:
                    return self._json({"ok": False, "error": "sala no encontrada"}, 404)
                for pid in parts:
                    conn = srv.CONNECTIONS.get(pid)
                    if conn:
                        try:
                            conn.send_notification(3002, pid, gid, pid, "Sala cerrada por administración", len(parts))
                        except Exception:
                            pass
                log_admin(f"close room gid={gid} participants={parts}", actor=actor,
                          action="room_close", target=str(gid))
                return self._json({"ok": True})

            if path == "/api/rooms/kick":
                try:
                    gid = int(body.get("gid"))
                    pid = int(body.get("pid"))
                except (TypeError, ValueError):
                    return self._json({"ok": False, "error": "gid/pid inválidos"}, 400)
                with srv.LOCK:
                    parts = srv.MATCH_PARTICIPANTS.get(gid)
                    if parts is None:
                        return self._json({"ok": False, "error": "sala no encontrada"}, 404)
                    if pid in parts:
                        parts.remove(pid)
                    sess = srv.MATCH_SESSIONS.get(gid)
                    if sess is not None:
                        try:
                            sess.num_participants = len(parts)
                        except Exception:
                            pass
                    remaining = list(parts)
                conn = srv.CONNECTIONS.get(pid)
                if conn:
                    try:
                        conn.send_notification(3002, pid, gid, pid, "Expulsado de la sala por administración", len(remaining))
                    except Exception:
                        pass
                log_admin(f"room kick gid={gid} pid={pid}", actor=actor, action="room_kick", target=f"{gid}:{pid}")
                return self._json({"ok": True})

            if path == "/api/datastore/delete":
                try:
                    did = int(body.get("id"))
                except (TypeError, ValueError):
                    return self._json({"ok": False, "error": "id inválido"}, 400)
                with srv.LOCK:
                    existed = did in srv.DATASTORE or did in srv.DATASTORE_META
                if existed:
                    srv.remove_datastore_object(did)
                try:
                    blob = srv.DS_DIR / f"{did}.bin"
                    if blob.is_file():
                        blob.unlink()
                except OSError:
                    pass
                if not existed:
                    return self._json({"ok": False, "error": "objeto no encontrado"}, 404)
                log_admin(f"datastore delete id={did}", actor=actor, action="datastore_delete", target=str(did))
                return self._json({"ok": True})

            return self._json({"ok": False, "error": "not found"}, 404)
        except Exception as e:
            return self._json({"ok": False, "error": str(e)}, 500)


class NetplayRelay:
    """UDP room relay for the rollback netplay mode (protocol in runtime/src/netplay/relay_proto.h).

    Pairs one host and one client per room and forwards their game datagrams between them. Optional latency/jitter
    (ms) are useful for local jitter tests; keep both at 0 on a real server.
    """
    MAGIC = 0x524C5901
    REG_HOST, REG_JOIN, PAIRED, WAITING, REFUSED, LIST_ROOMS, ROOM_LIST = 1, 2, 3, 4, 5, 6, 7
    ROLE_HOST, ROLE_CLIENT = 0, 1
    ROOM_LEN = 32
    MAX_ROOMS_LISTED = 16
    PEER_STALE_NS = 15_000_000_000
    ROOM_ACTIVE_NS = 3_000_000_000

    def __init__(self, bind, port, latency_ms=0, jitter_ms=0):
        self.bind = str(bind or "0.0.0.0")
        self.port = int(port)
        self.latency_ns = max(0, int(latency_ms)) * 1_000_000
        self.jitter_ns = max(0, int(jitter_ms)) * 1_000_000
        self.stop_event = threading.Event()
        self.sock = None
        self.thread = None
        self.seq = 0
        self.rooms = {}  # name -> {"host": (ip,port) | None, "client": (ip,port) | None}
        self.peers = {}  # (ip,port) -> {"room", "role", "paired", "last_seen"}
        self.pending = []  # heap of (send_ns, counter, dest, data)
        self.pending_seq = 0

    def start(self):
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind((self.bind, self.port))
        self.port = int(sock.getsockname()[1])
        sock.setblocking(False)
        self.sock = sock
        self.thread = threading.Thread(target=self._serve, name="netplay-relay", daemon=True)
        self.thread.start()
        srv.emit(f"* netplay relay UDP escuchando en {self.bind}:{self.port} "
                 f"(latencia {self.latency_ns // 1_000_000} ms, jitter {self.jitter_ns // 1_000_000} ms)")
        return True

    def stop(self):
        self.stop_event.set()
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None

    def active_rooms(self):
        now = time.monotonic_ns()
        n = 0
        for room in self.rooms.values():
            h, c = room.get("host"), room.get("client")
            if (h and self._alive(h, now)) or (c and self._alive(c, now)):
                n += 1
        return n

    def _alive(self, addr, now):
        peer = self.peers.get(addr)
        return peer is not None and (now - peer["last_seen"]) <= self.PEER_STALE_NS

    def _hdr(self, typ):
        self.seq = (self.seq + 1) & 0xFFFFFFFF
        return struct.pack("<IB3xI", self.MAGIC, typ, self.seq)

    def _room_bytes(self, room):
        raw = room.encode("utf-8", "replace")[: self.ROOM_LEN - 1]
        return raw + b"\0" * (self.ROOM_LEN - len(raw))

    def _send_raw(self, dest, data):
        if self.sock is None:
            return
        try:
            self.sock.sendto(data, dest)
        except OSError:
            pass

    def _send_status(self, dest, typ, room, status):
        self._send_raw(dest, self._hdr(typ) + self._room_bytes(room) + bytes([status & 0xFF, 0, 0, 0]))

    def _send_paired(self, dest, room, role):
        self._send_raw(dest, self._hdr(self.PAIRED) + self._room_bytes(room) + bytes([role & 0xFF, 0, 0, 0]))

    def _schedule(self, dest, data, now):
        delay = self.latency_ns + (random.randrange(self.jitter_ns) if self.jitter_ns else 0)
        if delay <= 0:
            self._send_raw(dest, data)
            return
        self.pending_seq += 1
        heapq.heappush(self.pending, (now + delay, self.pending_seq, dest, data))

    def _cleanup(self, now):
        for key in list(self.peers):
            if now - self.peers[key]["last_seen"] > self.PEER_STALE_NS:
                del self.peers[key]
        for name in list(self.rooms):
            room = self.rooms[name]
            h, c = room.get("host"), room.get("client")
            if not ((h and self._alive(h, now)) or (c and self._alive(c, now))):
                del self.rooms[name]

    def _handle_control(self, addr, data, now):
        try:
            magic, typ, _seq = struct.unpack_from("<IB3xI", data, 0)
        except struct.error:
            return
        if magic != self.MAGIC:
            return
        if typ in (self.REG_HOST, self.REG_JOIN):
            if len(data) < 12 + 32:
                return
            raw_room = data[12:44].split(b"\0", 1)[0].decode("utf-8", "replace")
            room_name = raw_room or "default"
        if typ == self.REG_HOST:
            room = self.rooms.setdefault(room_name, {"host": None, "client": None})
            same = room.get("host") == addr
            if room.get("host") and not same and self._alive(room["host"], now):
                self._send_status(addr, self.REFUSED, room_name, 1)
                return
            room["host"] = addr
            peer = self.peers.setdefault(addr, {"room": room_name, "role": self.ROLE_HOST, "paired": False, "last_seen": now})
            peer.update(room=room_name, role=self.ROLE_HOST, last_seen=now)
            client = room.get("client")
            if client and self._alive(client, now):
                peer["paired"] = True
                self.peers[client]["paired"] = True
                self._send_paired(addr, room_name, self.ROLE_HOST)
                self._send_paired(client, room_name, self.ROLE_CLIENT)
                if not same:
                    srv.emit(f"* relay: sala '{room_name}' emparejada {addr[0]}:{addr[1]} <-> {client[0]}:{client[1]}")
            else:
                peer["paired"] = False
                if not same:
                    srv.emit(f"* relay: host {addr[0]}:{addr[1]} esperando cliente en sala '{room_name}'")
                    self._send_status(addr, self.WAITING, room_name, self.WAITING)
        elif typ == self.REG_JOIN:
            room = self.rooms.get(room_name)
            host = room.get("host") if room else None
            if not host or not self._alive(host, now):
                self._send_status(addr, self.REFUSED, room_name, 2)
                return
            same = room.get("client") == addr
            if room.get("client") and not same and self._alive(room["client"], now):
                self._send_status(addr, self.REFUSED, room_name, 1)
                return
            room["client"] = addr
            peer = self.peers.setdefault(addr, {"room": room_name, "role": self.ROLE_CLIENT, "paired": True, "last_seen": now})
            peer.update(room=room_name, role=self.ROLE_CLIENT, paired=True, last_seen=now)
            if host in self.peers:
                self.peers[host]["paired"] = True
            if not same:
                srv.emit(f"* relay: cliente {addr[0]}:{addr[1]} unido a sala '{room_name}'")
            self._send_paired(host, room_name, self.ROLE_HOST)
            self._send_paired(addr, room_name, self.ROLE_CLIENT)
        elif typ == self.LIST_ROOMS:
            entries = []
            for name, room in self.rooms.items():
                if len(entries) >= self.MAX_ROOMS_LISTED:
                    break
                host, client = room.get("host"), room.get("client")
                if not host or not self._alive(host, now):
                    continue
                active = (now - self.peers[host]["last_seen"] <= self.ROOM_ACTIVE_NS or
                          bool(client and self._alive(client, now) and
                               now - self.peers[client]["last_seen"] <= self.ROOM_ACTIVE_NS))
                raw = self._room_bytes(name)
                entries.append(struct.pack("<32sBBBBB", raw, 1, 1 if client else 0,
                                           1 if (host and client) else 0, 1 if active else 0, 0))
            msg = (self._hdr(self.ROOM_LIST) + bytes([len(entries) & 0xFF, 0, 0, 0]) + b"".join(entries))
            self._send_raw(addr, msg)

    def _forward(self, addr, data, now):
        peer = self.peers.get(addr)
        if not peer or not peer.get("paired"):
            return
        room = self.rooms.get(peer["room"])
        if not room:
            return
        dest = room.get("client") if peer["role"] == self.ROLE_HOST else room.get("host")
        if not dest:
            return
        self._schedule(dest, bytes(data), now)

    def _serve(self):
        last_cleanup = time.monotonic_ns()
        while not self.stop_event.is_set():
            now = time.monotonic_ns()
            if now - last_cleanup > 5_000_000_000:
                self._cleanup(now)
                last_cleanup = now
            timeout = 0.05
            if self.pending:
                delta = self.pending[0][0] - now
                timeout = max(0.0, min(0.05, delta / 1e9))
            sock = self.sock
            if sock is None:
                break
            try:
                ready, _, _ = select.select([sock], [], [], timeout)
            except (OSError, ValueError):
                if self.stop_event.is_set():
                    break
                continue
            if ready:
                while True:
                    try:
                        data, addr = sock.recvfrom(65535)
                    except BlockingIOError:
                        break
                    except OSError:
                        break
                    now2 = time.monotonic_ns()
                    peer = self.peers.get(addr)
                    if peer is not None:
                        peer["last_seen"] = now2
                    if len(data) >= 4 and struct.unpack_from("<I", data, 0)[0] == self.MAGIC:
                        self._handle_control(addr, data, now2)
                    else:
                        self._forward(addr, data, now2)
            now = time.monotonic_ns()
            while self.pending and self.pending[0][0] <= now:
                _t, _s, dest, data = heapq.heappop(self.pending)
                self._send_raw(dest, data)


def start_admin_server(bind, port):
    try:
        httpd = AdminHTTPServer((bind, port), AdminHandler)
    except OSError as e:
        srv.emit(f"! admin UI no pudo abrir {bind}:{port}: {e}")
        return None
    t = threading.Thread(target=httpd.serve_forever, name="admin-http", daemon=True)
    t.start()
    srv.emit(f"* admin UI escuchando en http://{bind}:{port}/ (público: /status)")
    return httpd


def print_firewall(cfg):
    nex_port = int(cfg["nex_port"])
    print("Puertos a abrir en el VPS / firewall:")
    print(f"  TCP {nex_port}   -> servidor NEX/WebSocket y API de cuentas")
    print("  UDP 10025,10125 -> NAT check NNCS (en las dos IPs de nncs_ips)")
    print("  UDP 33334,33335 -> sinkholes/probes NNCS")
    print(f"  TCP {int(cfg['admin_port'])}   -> panel web (solo si se expone; preferible SSH/Cloudflare Access)")
    if cfg.get("relay_enabled", True):
        print(f"  UDP {int(cfg.get('relay_port', 27016))}   -> relay de netplay rollback (empareja host/cliente por sala)")
    print("  UDP P2P         -> el tráfico de combate va directo entre jugadores (NAT traversal)")

def check_config(cfg):
    errors = []
    if not srv._HAVE_NEX:
        errors.append("dependencias NEX no disponibles (NintendoClients/anynet): "
                      f"{getattr(srv, '_NEX_IMPORT_ERROR', 'error de importación')}; "
                      "ejecuta pip install -r tools/requirements-dedicated.txt")
    if not str(cfg.get("public_address", "")).strip():
        errors.append("public_address vacío")
    if not (1 <= int(cfg.get("nex_port", 0)) <= 65535):
        errors.append("nex_port inválido")
    if not (1 <= int(cfg.get("admin_port", 0)) <= 65535):
        errors.append("admin_port inválido")
    if cfg.get("relay_enabled", True) and not (1 <= int(cfg.get("relay_port", 0)) <= 65535):
        errors.append("relay_port inválido")
    nncs = cfg.get("nncs_ips") or []
    if len(nncs) < 2:
        errors.append("nncs_ips necesita dos direcciones")
    elif nncs[0] == nncs[1] and not str(cfg.get("udp_bind_address") or "").strip():
        errors.append("nncs_ips debe tener dos IPs distintas (requisito del NAT check)")
    if not cfg.get("admin_password_hash") and not cfg.get("admin_password"):
        errors.append("aviso: panel sin contraseña; no lo expongas fuera de localhost")
    return errors


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--config", default="private/p4au/dedicated_server.json",
                    help="archivo JSON de configuración (default private/p4au/dedicated_server.json)")
    ap.add_argument("--nex-port", type=int, default=None, help="puerto TCP del servidor NEX (default 8080)")
    ap.add_argument("--public-address", default=None,
                    help="IP pública/anunciada en las StationURL (default 127.0.0.1)")
    ap.add_argument("--log", default=None, help="archivo de log del protocolo")
    ap.add_argument("--db", "--database", dest="database_file", default=None,
                    help="archivo SQLite de persistencia (default private/p4au/dedicated.db)")
    ap.add_argument("--datastore-dir", default=None,
                    help="directorio base del DataStore (default private/p4au/online_datastore)")
    ap.add_argument("--admin-bind", default=None, help="IP de escucha de la interfaz web (default 127.0.0.1)")
    ap.add_argument("--admin-port", type=int, default=None, help="puerto de la interfaz web (default 8081)")
    ap.add_argument("--require-accounts", action="store_true", default=None,
                    help="rechazar PIDs que no tengan cuenta registrada")
    ap.add_argument("--no-admin", action="store_true", help="no iniciar la interfaz web")
    ap.add_argument("--check-config", action="store_true", help="validar la configuración y salir")
    ap.add_argument("--print-firewall", action="store_true", help="mostrar los puertos de firewall recomendados y salir")
    args = ap.parse_args()

    global CFG, CONFIG_PATH, STARTED_AT
    CONFIG_PATH = Path(args.config).expanduser().resolve()
    overrides = {
        "nex_port": args.nex_port,
        "public_address": args.public_address,
        "log_file": args.log,
        "database_file": args.database_file,
        "datastore_dir": args.datastore_dir,
        "admin_bind": args.admin_bind,
        "admin_port": args.admin_port,
        "require_accounts": args.require_accounts,
    }
    CFG = load_config(CONFIG_PATH, overrides)
    STARTED_AT = time.time()
    if args.print_firewall:
        print_firewall(CFG)
        return
    issues = check_config(CFG)
    if args.check_config:
        print(f"Configuración: {CONFIG_PATH}")
        print(f"  NEX: {CFG['public_address']}:{CFG['nex_port']}")
        print(f"  NNCS: {', '.join(CFG['nncs_ips'])}  UDP: 10025,10125,33334,33335")
        if CFG.get("relay_enabled", True):
            print(f"  Relay rollback: UDP {CFG.get('relay_bind', '0.0.0.0')}:{CFG.get('relay_port', 27016)} "
                  f"(latencia {CFG.get('relay_latency_ms', 0)} ms, jitter {CFG.get('relay_jitter_ms', 0)} ms)")
        else:
            print("  Relay rollback: desactivado")
        print(f"  Panel: http://{CFG['admin_bind']}:{CFG['admin_port']}/  (público: /status)")
        print(f"  SQLite: {CFG['database_file']}")
        print(f"  DataStore: {CFG['datastore_dir']}")
        print(f"  Contraseña admin: {'sí' if (CFG.get('admin_password') or CFG.get('admin_password_hash')) else 'no'}")
        if issues:
            for issue in issues:
                print(("WARN: " if issue.startswith("aviso:") else "ERROR: ") + issue)
            if any(not i.startswith("aviso:") for i in issues):
                sys.exit(1)
        else:
            print("Configuración OK")
        return

    # Resolve relative data paths from the current working directory before the listeners start.
    cwd = Path.cwd()
    for key in ("datastore_dir", "database_file", "log_file"):
        p = Path(str(CFG.get(key) or "")).expanduser()
        if not p.is_absolute():
            CFG[key] = str((cwd / p).resolve())
    save_config()
    srv.SERVER_ADDRESS = str(CFG["public_address"])
    stop = threading.Event()
    srv.SERVER_PORT = int(CFG["nex_port"])
    srv.DS_DIR = Path(CFG["datastore_dir"])
    srv.STORE_PATH = str(CFG["database_file"])
    srv.DS_DIR.mkdir(parents=True, exist_ok=True)
    apply_runtime_config()
    srv.emit(f"* dedicated config: {CONFIG_PATH}")
    for issue in issues:
        if issue.startswith("aviso:"):
            srv.emit("! " + issue)
    if not CFG.get("admin_password") and not CFG.get("admin_password_hash") and str(CFG.get("admin_bind")) not in ("127.0.0.1", "localhost", "::1"):
        srv.emit("! admin_bind no es localhost y no hay admin_password: protege la interfaz o usa SSH tunnel")
    srv.start_server([int(CFG["nex_port"])], str(CFG["log_file"] or "-"))
    try:
        srv.ensure_store()
    except Exception as e:
        srv.emit(f"! database init failed: {e}")
    admin = None
    if not args.no_admin:
        admin = start_admin_server(str(CFG["admin_bind"]), int(CFG["admin_port"]))
        if admin:
            print(f"* Abre la interfaz en http://{CFG['admin_bind']}:{CFG['admin_port']}/  (público /status)", flush=True)
    relay = None
    if CFG.get("relay_enabled", True):
        try:
            relay = NetplayRelay(CFG.get("relay_bind", "0.0.0.0"), int(CFG.get("relay_port", 27016)),
                                 CFG.get("relay_latency_ms", 0), CFG.get("relay_jitter_ms", 0))
            relay.start()
        except OSError as e:
            srv.emit(f"! netplay relay no pudo abrir UDP {CFG.get('relay_bind', '0.0.0.0')}:{CFG.get('relay_port', 27016)}: {e}")
            relay = None

    def _stop(signum, frame):
        stop.set()

    try:
        signal.signal(signal.SIGINT, _stop)
        signal.signal(signal.SIGTERM, _stop)
    except ValueError:
        pass
    try:
        while not stop.wait(0.5):
            pass
    except KeyboardInterrupt:
        pass
    if relay is not None:
        relay.stop()
    srv.emit("# dedicated server stopped")
    if admin:
        try:
            admin.shutdown()
        except Exception:
            pass
    if srv.STORE:
        try:
            srv.STORE.close()
        except Exception:
            pass


if __name__ == "__main__":
    main()
