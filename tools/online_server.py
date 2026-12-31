#!/usr/bin/env python3
"""Private-server scaffold for P4AU's own online (nn::nex over PRUDPLite/WebSocket).

Known flow (2026-12-24 captures):
  1. The game's RED menu resolves its station host and connects over TCP. TLS is faked as
     plaintext by the runtime's `ssl` service (docs/online-privado.md).
  2. It upgrades the connection to a WebSocket:
         GET / HTTP/1.1 / Upgrade: websocket / Sec-WebSocket-Key: NEX /
         Sec-WebSocket-Version: 13 / Sec-WebSocket-Protocol: NEX
  3. WebSocket binary frames carry Nintendo's PRUDPLite packets (Switch NEX transport):
         u8  magic=0x80, u8 option_size, u16 payload_size,
         u8 stream_types (src<<4|dst), u8 src_port, u8 dst_port, u8 fragment_id,
         u16 type_flags (type | flags<<4), u16 packet_id,
         options[option_size], payload[payload_size]
     The game connects first to the authentication server (dest_port=1): SYN -> SYN+ACK ->
     CONNECT -> CONNECT+ACK, then reliable DATA packets carrying NEX RMC calls.

This script completes the WebSocket upgrade and the PRUDPLite handshake, ACKs reliable
packets, and logs each DATA payload for the next protocol layer (NEX RMC).

Usage:
    python3 tools/online_server.py --tcp 8080 --log private/p4au/online_server.log
    NX_NET_DNS="*=127.0.0.1:8080" ...   (or NX_NET_DNS="*=127.0.0.1" with root on 443)
"""
import argparse
import base64
import collections
import datetime
import hashlib
import hmac
import json
import os
import queue
import secrets
import socket
import struct
import sys
import threading
import time
from pathlib import Path

from p4au_store import Store, StoreError

# NintendoClients (cloned under private/third_party, or installed from requirements-dedicated.txt) supplies the
# NEX RMC/Kerberos struct definitions.
_NC = Path(__file__).resolve().parents[1] / "private" / "third_party" / "NintendoClients"
if _NC.is_dir():
    sys.path.insert(0, str(_NC))
# Python < 3.14 evaluates class-body annotations eagerly. NintendoClients annotates PRUDP fields with
# anynet.queue.Queue[bytes], but anynet's Queue class isn't subscriptable (Python 3.14 defers annotations, hiding
# it). Give it a no-op __class_getitem__ so the server also imports on Ubuntu 24.04's Python 3.12.
try:
    import anynet.queue as _anynet_queue
    if not hasattr(_anynet_queue.Queue, "__class_getitem__"):
        _anynet_queue.Queue.__class_getitem__ = classmethod(lambda cls, item: cls)
except Exception:
    pass
try:
    from nintendo.nex import authentication, common as nex_common, kerberos, settings as nex_settings, streams as nex_streams
    from nintendo.nex import authentication as nex_auth, ranking2 as nex_ranking2, datastore as nex_datastore, matchmaking as nex_matchmaking, notification as nex_notification, messaging as nex_messaging
    try:
        from nintendo.nex import friends as nex_friends
    except Exception:
        nex_friends = None
    _HAVE_NEX = True
except Exception as _e:  # pragma: no cover - only hit when the clone / venv deps are missing
    _HAVE_NEX = False
    _NEX_IMPORT_ERROR = _e

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
SIG_KEY = bytes.fromhex("26c31f381e46d6eb38e1af6ab70d11")
LOCK = threading.RLock()
LOG = None
LOG_LINES = collections.deque(maxlen=5000)  # recent lines for the dedicated-server web UI
LOG_QUEUE = queue.Queue()
_LOG_THREAD = None


def _log_writer():
    """Drain queued log lines off the packet/network threads (file/stdout flush used to hold the global
    LOCK on every RMC line, adding latency and jitter when several packets/probes arrive together)."""
    while True:
        item = LOG_QUEUE.get()
        if item is None:
            return
        lines = [item]
        while len(lines) < 256:
            try:
                nxt = LOG_QUEUE.get_nowait()
            except queue.Empty:
                break
            if nxt is None:
                LOG_QUEUE.put(None)
                break
            lines.append(nxt)
        text = "\n".join(lines) + "\n"
        try:
            sys.stdout.write(text)
            sys.stdout.flush()
        except Exception:
            pass
        logf = LOG
        if logf is not None:
            try:
                logf.write(text)
                logf.flush()
            except Exception:
                pass


def _ensure_log_writer():
    global _LOG_THREAD
    if _LOG_THREAD is None or not _LOG_THREAD.is_alive():
        _LOG_THREAD = threading.Thread(target=_log_writer, daemon=True, name="p4au-log")
        _LOG_THREAD.start()


SERVER_STARTED_AT = time.time()

SERVER_CONFIG = {
    "server_name": "p4au-private",
    "motd": "",
    "public_address": "127.0.0.1",
    "nex_port": 8080,
    "nncs_ips": ["127.0.0.1", "127.0.0.2"],
    "udp_dummy_ip": "127.0.0.1",
    # Bind all UDP listeners (NNCS NAT check + dummy probes) on this address instead of each nncs IP. "0.0.0.0" makes
    # a LAN server reachable from other devices (a PC usually has one LAN IP, not 127.0.0.1 and 127.0.0.2).
    "udp_bind_address": "",
    "datastore_dir": "private/p4au/online_datastore",
    "database_file": "private/p4au/dedicated.db",
    "max_players": 100,
    "max_rooms": 100,
    "allow_new_rooms": True,
    "banned_pids": [],
    # Optional per-PID external endpoint override ("pid": "ip:port"), for tests through a tunnel/relay.
    "nat_endpoints": {},
    # Relay/tunnel tests: advertise each client's public/overridden endpoint in NAT-probe stations too, instead of
    # its LAN address from Register (keeps P2P probes on the tunnel/loopback path).
    "probe_station_public": False,
    "require_accounts": False,
    "max_datastore_object_bytes": 16 * 1024 * 1024,
    "max_datastore_objects": 2000,
    "max_save_bytes": 16 * 1024 * 1024,
    "max_connections_per_ip": 32,
    "max_frame_bytes": 1024 * 1024,
    "max_prudp_payload": 256 * 1024,
    "max_fragments_bytes": 1024 * 1024,
}

SERVER_PORT = 8080
SERVER_ADDRESS = "127.0.0.1"
STORE = None
STORE_PATH = "private/p4au/dedicated.db"
STATS = {
    "tcp_connections_total": 0,
    "tcp_connections_active": 0,
    "rmc_requests": 0,
    "rmc_errors": 0,
    "rmc_unhandled": {},
    "auth_ok": 0,
    "auth_rejected": 0,
    "rooms_created": 0,
    "rooms_joined": 0,
    "referee_rounds_started": 0,
    "referee_rounds_ended": 0,
    "datastore_uploads": 0,
    "datastore_downloads": 0,
    "account_registrations": 0,
    "account_logins": 0,
}
ACTIVE_BY_IP = collections.Counter()


def record_stat(name, delta=1):
    with LOCK:
        STATS[name] = STATS.get(name, 0) + delta


def record_unhandled(protocol, method):
    key = f"{protocol}:{method}"
    with LOCK:
        counts = STATS.setdefault("rmc_unhandled", {})
        counts[key] = counts.get(key, 0) + 1
    emit(f"{now()} RMC   UNHANDLED protocol={protocol} method={method} (#{counts.get(key, 1)})")


def ensure_store():
    global STORE
    with LOCK:
        if STORE is None:
            STORE = Store(STORE_PATH)
        return STORE


def stats_snapshot():
    with LOCK:
        snap = dict(STATS)
        snap["rmc_unhandled"] = dict(STATS.get("rmc_unhandled", {}))
    return snap


def is_pid_banned(pid):
    try:
        if int(pid) in set(int(x) for x in (SERVER_CONFIG.get("banned_pids") or [])):
            return True
    except Exception:
        pass
    try:
        return bool(ensure_store().is_banned(int(pid)))
    except Exception:
        return False


SESSIONS = {}  # target_pid -> (session_key, client_pid, settings)
TARGET_PID = 100

MATCH_SESSIONS = {}  # gid -> MatchmakeSession
MATCH_PARTICIPANTS = {}  # gid -> [pid]
NEXT_GID = 1
NEXT_CONNECTION_ID = 1  # unique CID/RVCID handed to each secure NEX connection (game stores it in its station URLs)
NEXT_RMC_CALL = 1  # server-initiated RMC call ids (notifications)

AUTH_SESSIONS = []   # [(session_key, client_pid, settings)] from ValidateAndRequestTicketWithParam
CONNECTIONS = {}     # client_pid -> PrudpSession (secure server connection), for notifications
# Ephemeral Friends V2 data (the persistent friend graph/requests live in SQLite): last NNAInfo/presence/comment/
# preference sent by each client, plus the in-memory blacklist. Friends V2 has no private-data endpoint.
FRIEND_PROFILES = {}    # pid -> {"nna_info", "presence", "birthday", "comment", "preference", "updated"}
FRIEND_BLACKLIST = {}   # pid -> {other_pid: since_timestamp}


# NEX notification types (Protocol 14 NotificationEvent.type).
NOTIF_PARTICIPANT_JOINED = 3001
NOTIF_PARTICIPATION_CANCELLED = 3002
NOTIF_PARTICIPANT_DISCONNECTED = 3007
NOTIF_PARTICIPATION_ENDED = 3008
NOTIF_OWNERSHIP_CHANGED = 4000
NOTIF_GATHERING_UNREGISTERED = 109000
NOTIF_HOST_CHANGED = 110000
# Gathering flags (Gathering::m_uiFlags). P4AU creates rooms with 0x600, which asks the server to deliver
# participation events to every participant (including the one leaving).
GATHERING_FLAG_MIGRATE_OWNER = 0x10
GATHERING_FLAG_NOTIFY_ALL = 0x200
GATHERING_FLAG_NOTIFY_ALL_REPRODUCIBLE = 0x400


def _remove_room_participant(gid, pid):
    """Remove pid from a gathering without leaving stale owner/host pointers.

    Standard NEX behaviour: the last participant closes the room; when the owner leaves, the room is
    unregistered unless the gathering has the MigrateOwner flag (0x10), in which case ownership/host move
    to a remaining participant. Returns the state the caller needs to notify the clients outside LOCK.
    """
    with LOCK:
        sess = MATCH_SESSIONS.get(gid)
        parts = MATCH_PARTICIPANTS.get(gid)
        old_parts = list(parts or [])
        was_member = parts is not None and pid in parts
        if was_member:
            parts.remove(pid)
        owner = int(getattr(sess, "owner", 0) or 0) if sess is not None else 0
        host = int(getattr(sess, "host", 0) or 0) if sess is not None else 0
        flags = int(getattr(sess, "flags", 0) or 0) if sess is not None else 0
        remaining = list(parts or [])
        owner_left = was_member and owner == pid
        host_left = was_member and host == pid
        owner_changed = False
        host_changed = False
        dissolved = False
        reason = ""
        new_owner = owner or host or pid
        if was_member:
            if sess is not None:
                if not remaining:
                    MATCH_SESSIONS.pop(gid, None)
                    MATCH_PARTICIPANTS.pop(gid, None)
                    dissolved = True
                    reason = "empty"
                elif owner_left and not (flags & GATHERING_FLAG_MIGRATE_OWNER):
                    # Without MigrateOwner the gathering dies with its owner (P4AU uses flags 0x600,
                    # so a host leaving the lobby closes the room for everyone).
                    MATCH_SESSIONS.pop(gid, None)
                    MATCH_PARTICIPANTS.pop(gid, None)
                    dissolved = True
                    reason = "owner_left"
                    new_owner = pid
                else:
                    sess.num_participants = len(remaining)
                    if owner_left or host_left:
                        if owner_left:
                            new_owner = remaining[0]
                            sess.owner = new_owner
                            owner_changed = True
                        if host_left or owner_left:
                            if host_left:
                                new_host = remaining[0] if owner_left else (owner or remaining[0])
                                sess.host = new_host
                                host_changed = True
                        owner = int(getattr(sess, "owner", 0) or 0)
                        host = int(getattr(sess, "host", 0) or 0)
                        new_owner = owner or host or new_owner
            elif parts is not None and not parts:
                MATCH_PARTICIPANTS.pop(gid, None)
                dissolved = True
                reason = "empty"
        return {
            "gid": gid,
            "pid": pid,
            "old_parts": old_parts,
            "remaining": remaining,
            "was_member": was_member,
            "flags": flags,
            "dissolved": dissolved,
            "reason": reason,
            "owner": owner or host or pid,
            "host": host,
            "new_owner": new_owner,
            "owner_left": owner_left,
            "owner_changed": owner_changed,
            "host_changed": host_changed,
        }


def _participation_targets(info, include_leaver=True):
    """Who receives 3002/3007/3008 notifications for a participation change.

    With the notify-all gathering flags every original participant receives them (including the player
    who left; P4AU waits for its own 3008 after EndParticipation). Otherwise only the owner does.
    """
    old_parts = list(info.get("old_parts") or [])
    pid = info["pid"]
    remaining = list(info.get("remaining") or [])
    flags = int(info.get("flags") or 0)
    if flags & (GATHERING_FLAG_NOTIFY_ALL | GATHERING_FLAG_NOTIFY_ALL_REPRODUCIBLE):
        targets = old_parts
    elif info.get("owner_changed"):
        targets = remaining
    else:
        owner = int(info.get("owner") or 0)
        targets = [owner] if owner else []
    if not include_leaver:
        targets = [t for t in targets if t != pid]
    seen = set()
    out = []
    for t in targets:
        if t and t not in seen:
            seen.add(t)
            out.append(t)
    return out


def _send_notif(conn, kind, source_pid, gid, p2=0, text="", p3=0, label="notification"):
    try:
        conn.send_notification(kind, source_pid, gid, p2, text or "", p3)
        return True
    except Exception as e:
        emit(f"{now()} MM    {label} kind={kind} gid={gid} to pid={getattr(conn, 'pid', '?')} failed: {e}")
        return False


def _notify_room_leave(session, info, kind=NOTIF_PARTICIPATION_ENDED, message="", include_leaver=True,
                       include_leaver_for_dissolve=True):
    """Send the NEX notifications for a leave/dissolution.

    EndParticipation -> 3008, CancelParticipation -> 3002, disconnect -> 3007, and 109000 when the
    gathering is unregistered. Field layout matches NEX: pidSource=leaver, param1=gid, param2=leaver pid.
    """
    if not info.get("was_member"):
        return
    pid = info["pid"]
    gid = info["gid"]
    if info["dissolved"]:
        if info["reason"] == "owner_left":
            # The owner left without MigrateOwner: everyone still in the room gets 109000.
            targets = list(info["remaining"])
        elif info["reason"] == "empty":
            # The last participant leaving can still need 109000 (P4AU waits for it before closing the room
            # screen); on disconnect the leaver is gone, so there is nobody to notify.
            targets = list(info["old_parts"]) if include_leaver_for_dissolve else []
        else:
            targets = list(info["old_parts"]) if include_leaver_for_dissolve else list(info["remaining"])
        for target in targets:
            if target == pid and not include_leaver_for_dissolve:
                continue
            conn = CONNECTIONS.get(target)
            if conn is None and target == pid:
                conn = session
            if conn is None:
                continue
            _send_notif(conn, NOTIF_GATHERING_UNREGISTERED, pid, gid, 0, "", 0, "unregister notification")
        return

    # Participation event (3008/3002/3007): source = the leaving participant.
    for target in _participation_targets(info, include_leaver=include_leaver):
        conn = CONNECTIONS.get(target)
        if conn is None and target == pid:
            conn = session
        if conn is None:
            continue
        _send_notif(conn, kind, pid, gid, pid, message, 0, "participation notification")

    # Ownership/host migration notifications (only when MigrateOwner is set and the owner left).
    if info.get("owner_changed") or info.get("host_changed"):
        # Participation events above already reached targets; ownership changed goes to remaining players.
        for target in list(info["remaining"]):
            conn = CONNECTIONS.get(target)
            if conn is None:
                continue
            if info.get("owner_changed"):
                _send_notif(conn, NOTIF_OWNERSHIP_CHANGED, pid, gid,
                            int(info.get("new_owner") or 0), "", 0, "ownership notification")
            if info.get("host_changed"):
                _send_notif(conn, NOTIF_HOST_CHANGED, pid, gid, 0, "", 0, "host notification")

DATASTORE = {}       # data_id -> bytes (uploaded object body)
DATASTORE_META = {}  # data_id -> dict (name, size, owner, persistence, ...)
NEXT_DATA_ID = 1
DS_DIR = Path(__file__).resolve().parents[1] / "private" / "p4au" / "online_datastore"


def load_datastore():
    global NEXT_DATA_ID
    try:
        rows = ensure_store().load_datastore()
    except Exception as e:
        emit(f"{now()} DS    sqlite load error: {e}")
        return
    with LOCK:
        DATASTORE.clear()
        DATASTORE_META.clear()
        for did, (meta, blob) in rows.items():
            DATASTORE_META[did] = meta
            DATASTORE[did] = blob
            NEXT_DATA_ID = max(NEXT_DATA_ID, did + 1)


def _ds_meta_for_db(meta):
    """Strip internal pending markers before writing the public metadata to SQLite."""
    return {k: v for k, v in meta.items() if k not in ("pending", "delete_last", "received", "_pending_at")}


def _prune_pending_datastore_locked(max_age=300.0):
    """Drop uploads that never reached CompletePostObject (client closed/crashed) without touching saved data."""
    now = time.monotonic()
    stale = [did for did, meta in DATASTORE_META.items()
             if meta.get("pending") and now - float(meta.get("_pending_at", 0) or 0) > max_age]
    for did in stale:
        DATASTORE_META.pop(did, None)
        DATASTORE.pop(did, None)
    return stale


def save_datastore():
    try:
        store = ensure_store()
        with LOCK:
            items = [(did, _ds_meta_for_db(meta), DATASTORE.get(did, b""))
                     for did, meta in DATASTORE_META.items() if not meta.get("pending")]
        for did, meta, blob in items:
            store.save_datastore_object(did, meta, blob)
    except Exception as e:
        emit(f"{now()} DS    persist error: {e}")


def remove_datastore_object(data_id):
    with LOCK:
        DATASTORE.pop(data_id, None)
        DATASTORE_META.pop(data_id, None)
    try:
        return ensure_store().delete_datastore_object(data_id)
    except Exception as e:
        emit(f"{now()} DS    delete persist error: {e}")
        return False

TYPE_SYN = 0
TYPE_CONNECT = 1
TYPE_DATA = 2
TYPE_DISCONNECT = 3
TYPE_PING = 4
TYPE_NAMES = {0: "SYN", 1: "CONNECT", 2: "DATA", 3: "DISCONNECT", 4: "PING", 5: "USER", 6: "ROUTE", 7: "RAW"}
FLAG_ACK = 1
FLAG_RELIABLE = 2
FLAG_NEED_ACK = 4
FLAG_HAS_SIZE = 8


def now():
    t = datetime.datetime.now()
    return f"{t.strftime('%H:%M:%S')}.{t.microsecond // 1000:03d}"


def emit(line):
    LOG_LINES.append(line)
    LOG_QUEUE.put(line)


def hexdump(tag, data, limit=256):
    n = len(data)
    d = data[:limit]
    hexs = " ".join(f"{b:02x}" for b in d)
    asci = "".join(chr(b) if 32 <= b < 127 else "." for b in d)
    emit(f"{now()} {tag} {n}B: {hexs} |{asci}|")
    if n > limit:
        emit(f"{now()} {tag} ... ({n - limit} more bytes not shown)")


def recv_exact(rfile, n):
    data = b""
    while len(data) < n:
        chunk = rfile.read(n - len(data))
        if not chunk:
            return None
        data += chunk
    return data


def ws_send(conn, opcode, payload):
    """Send one unmasked server->client WebSocket frame (RFC 6455 server frames never mask)."""
    if len(payload) > int(SERVER_CONFIG.get("max_frame_bytes", 1024 * 1024)):
        raise ValueError("outgoing WebSocket frame too large")
    head = bytearray([0x80 | (opcode & 0x0F)])
    n = len(payload)
    if n < 126:
        head.append(n)
    elif n < 65536:
        head.append(126)
        head += struct.pack("!H", n)
    else:
        head.append(127)
        head += struct.pack("!Q", n)
    conn.sendall(bytes(head) + payload)


def ws_read_frame(rfile):
    hdr = recv_exact(rfile, 2)
    if hdr is None:
        return None
    b0, b1 = hdr[0], hdr[1]
    fin = bool(b0 & 0x80)
    opcode = b0 & 0x0F
    masked = bool(b1 & 0x80)
    length = b1 & 0x7F
    if length == 126:
        ext = recv_exact(rfile, 2)
        if ext is None:
            return None
        length = struct.unpack("!H", ext)[0]
    elif length == 127:
        ext = recv_exact(rfile, 8)
        if ext is None:
            return None
        length = struct.unpack("!Q", ext)[0]
    max_frame = int(SERVER_CONFIG.get("max_frame_bytes", 1024 * 1024))
    if length > max_frame:
        raise ValueError(f"WebSocket frame too large ({length} > {max_frame})")
    if opcode in (0x8, 0x9, 0xA) and (not fin or length > 125):
        raise ValueError("invalid WebSocket control frame")
    mask = recv_exact(rfile, 4) if masked else b"\x00\x00\x00\x00"
    if mask is None:
        return None
    payload = recv_exact(rfile, length) if length else b""
    if payload is None:
        return None
    if masked:
        payload = bytes(c ^ mask[i & 3] for i, c in enumerate(payload))
    return fin, opcode, masked, payload


# ---- PRUDPLite (Switch NEX transport over WebSocket) -----------------------------------
def lite_encode(ptype, flags, src_type, src_port, dst_type, dst_port, packet_id, options, payload,
                fragment_id=0):
    opt = b"".join(struct.pack("<BB", oid, len(val)) + val for oid, val in options)
    head = struct.pack(
        "<BBHBBBBHH",
        0x80, len(opt), len(payload),
        ((src_type & 0xF) << 4) | (dst_type & 0xF),
        src_port & 0xFF, dst_port & 0xFF, fragment_id & 0xFF,
        (ptype & 0xF) | ((flags & 0x3FF) << 4), packet_id & 0xFFFF,
    )
    return head + opt + payload


def lite_decode(data):
    """Parse the next complete PRUDPLite packet from data; returns (pkt, rest) or (None, data)."""
    if len(data) < 12:
        return None, data
    magic, opt_size, payload_size, types, src_port, dst_port, frag, type_flags, packet_id = struct.unpack_from(
        "<BBHBBBBHH", data, 0)
    if magic != 0x80:
        raise ValueError(f"not a PRUDPLite packet (magic {magic:#x})")
    if payload_size > int(SERVER_CONFIG.get("max_prudp_payload", 256 * 1024)):
        raise ValueError(f"PRUDPLite payload too large ({payload_size})")
    total = 12 + opt_size + payload_size
    if len(data) < total:
        return None, data
    options = {}
    p = 12
    end_opts = 12 + opt_size
    while p < end_opts:
        if p + 2 > end_opts:
            raise ValueError("truncated option header")
        oid, olen = data[p], data[p + 1]
        p += 2
        if p + olen > end_opts:
            raise ValueError("truncated option value")
        options[oid] = data[p:p + olen]
        p += olen
    pkt = {
        "type": type_flags & 0xF,
        "flags": type_flags >> 4,
        "src_type": types >> 4,
        "dst_type": types & 0xF,
        "src_port": src_port,
        "dst_port": dst_port,
        "fragment_id": frag,
        "packet_id": packet_id,
        "options": options,
        "payload": data[end_opts:total],
    }
    return pkt, data[total:]


def nex_string(s):
    data = s.encode("utf-8") + b"\0"
    return struct.pack("<H", len(data)) + data


def nex_structure(payload):
    return b"\x00" + struct.pack("<I", len(payload)) + payload


def rmc_response(protocol, method, call_id, body):
    # Response: protocol, bool(True) = success, call_id, method | 0x8000, body (see nintendo.nex.rmc).
    inner = struct.pack("<BBII", protocol & 0x7F, 1, call_id, (method | 0x8000) & 0xFFFFFFFF) + body
    return struct.pack("<I", len(inner)) + inner


def rmc_error_response(protocol, method, call_id, result):
    inner = struct.pack("<BBII", protocol & 0x7F, 0, result & 0xFFFFFFFF, call_id)
    return struct.pack("<I", len(inner)) + inner


def rmc_request_decode(data):
    if len(data) < 9:
        return None
    length = struct.unpack_from("<I", data, 0)[0]
    if length != len(data) - 4:
        return None
    p = data[4]
    protocol = p & 0x7F
    off = 5
    if protocol == 0x7F:
        protocol = struct.unpack_from("<H", data, off)[0]
        off += 2
    is_request = bool(p & 0x80)
    call_id, method = struct.unpack_from("<II", data, off)
    body = data[off + 8:]
    return {"request": is_request, "protocol": protocol, "call_id": call_id, "method": method, "body": body}


class PrudpSession:
    def __init__(self, conn, peer_addr):
        self.conn = conn
        self.peer_ip, self.peer_port = peer_addr
        self.buf = b""
        self.remote = None  # (src_type, src_port, minor, functions) from the client's SYN
        self.fragments = b""
        self.send_seq = 1  # our reliable DATA sequence id (first data packet id 1)
        self.client = {}   # negotiated server/client ports/types
        self.settings = None
        self.connection_id = 1
        self.pid = None
        self.natm = 0
        self.natf = 0
        self.public_ip = None
        self.public_port = None
        self.connected_at = time.time()
        self.secure_connected_at = None
        self.kicked = False
        self.send_lock = threading.Lock()
        if _HAVE_NEX:
            self.settings = nex_settings.load("switch")
            self.settings["nex.version"] = 40613
            self.settings["nex.client_version"] = 2
        self.urls = []

    def send_packet(self, pkt, options, payload=b""):
        data = lite_encode(
            pkt["type"], pkt["flags"],
            pkt["src_type"], pkt["src_port"], pkt["dst_type"], pkt["dst_port"],
            pkt["packet_id"], options, payload, pkt.get("fragment_id", 0),
        )
        emit(f"{now()} PRUDP-> {pkt['type_name']} flags={pkt['flags']:#x} id={pkt['packet_id']} "
             f"frag={pkt.get('fragment_id', 0)} {len(data)}B")
        hexdump("  raw", data, 128)
        with self.send_lock:
            ws_send(self.conn, 0x2, data)

    def connection_signature(self):
        ip, port = self.peer_ip, self.peer_port
        data = socket.inet_aton(ip) + struct.pack(">H", port)
        return hmac.digest(SIG_KEY, data, hashlib.md5)

    def handle_bytes(self, data):
        self.buf += data
        if len(self.buf) > int(SERVER_CONFIG.get("max_frame_bytes", 1024 * 1024)) * 2:
            self.buf = b""
            raise ValueError("PRUDPLite reassembly buffer too large")
        while True:
            pkt, rest = lite_decode(self.buf)
            if pkt is None:
                break
            self.buf = rest
            self.handle_packet(pkt)

    def handle_packet(self, pkt):
        ptype = pkt["type"]
        flags = pkt["flags"]
        pkt["type_name"] = TYPE_NAMES.get(ptype, f"type{ptype}")
        opts_show = {k: v.hex() for k, v in pkt["options"].items()}
        emit(f"{now()} PRUDP<- {pkt['type_name']} flags={flags:#x} ports {pkt['src_port']}->{pkt['dst_port']} "
             f"types {pkt['src_type']}->{pkt['dst_type']} id={pkt['packet_id']} frag={pkt['fragment_id']} "
             f"opts={opts_show} payload={len(pkt['payload'])}B")
        if pkt["payload"]:
            hexdump("  payload", pkt["payload"], 256)

        # Server-side port: auth server is port 1, secure server is port 2 (same WebSocket).
        srv_port = pkt["dst_port"]
        srv_type = pkt["dst_type"]

        def reply(ptype_, flags_, packet_id, options, payload=b"", fragment_id=None):
            self.send_packet({
                "type": ptype_, "flags": flags_, "type_name": TYPE_NAMES.get(ptype_, str(ptype_)),
                "src_type": srv_type, "src_port": srv_port,
                "dst_type": pkt["src_type"], "dst_port": pkt["src_port"],
                "packet_id": packet_id,
                "fragment_id": pkt["fragment_id"] if fragment_id is None else fragment_id,
            }, options, payload)

        if ptype == TYPE_SYN and not flags & FLAG_ACK:
            support = pkt["options"].get(0, b"\x00\x00\x00\x00")
            val = struct.unpack("<I", support.ljust(4, b"\x00"))[0]
            minor, funcs = val & 0xFF, (val >> 8) & 0xFFFFFFFF
            self.remote = (pkt["src_type"], pkt["src_port"], minor, funcs)
            # SYN/ACK: negotiate the same minor version (client rejects anything greater), echo functions.
            neg = minor | ((funcs & 0) << 8)
            opts = [(0, struct.pack("<I", neg)), (1, self.connection_signature())]
            reply(TYPE_SYN, FLAG_ACK, 0, opts)
        elif ptype == TYPE_CONNECT and not flags & FLAG_ACK:
            minor, funcs = (self.remote[2], self.remote[3]) if self.remote else (0, 0)
            neg = minor | ((funcs & 0) << 8)
            srv_port = pkt["dst_port"]
            self.client = {"type": pkt["src_type"], "port": pkt["src_port"], "srv_port": srv_port}
            # Authentication server (port 1): no Kerberos key, empty connection response.
            # Secure server (port 2): the CONNECT payload carries the ticket; accept it too (checked below).
            if srv_port == 2:
                check_value = 0
                try:
                    payload = pkt["payload"]
                    off = 0
                    l1 = struct.unpack_from("<I", payload, off)[0]
                    off += 4 + l1  # opaque Kerberos ticket internal
                    l2 = struct.unpack_from("<I", payload, off)[0]
                    off += 4
                    enc = payload[off:off + l2]
                    for key, _auth_pid, sset in AUTH_SESSIONS:
                        try:
                            plain = kerberos.KerberosEncryption(key).decrypt(enc)
                            st = nex_streams.StreamIn(plain, sset)
                            cpid = st.pid()
                            cid = st.u32()
                            check_value = st.u32()
                            self.pid = cpid
                            if cid:
                                self.connection_id = cid
                            else:
                                global NEXT_CONNECTION_ID
                                with LOCK:
                                    self.connection_id = NEXT_CONNECTION_ID
                                    NEXT_CONNECTION_ID += 1
                            self.secure_connected_at = time.time()
                            replaced = None
                            with LOCK:
                                current = CONNECTIONS.get(cpid)
                                if current is not None and current is not self:
                                    replaced = (current.peer_ip, current.peer_port)
                                    try:
                                        current.close_connection()
                                    except Exception:
                                        pass
                                CONNECTIONS[cpid] = self
                            emit(f"{now()} PRUDP   secure CONNECT pid={cpid} cid={cid} check={check_value:#x} "
                                 f"(ticket {l1}B accepted)")
                            if replaced is not None:
                                emit(f"{now()} PRUDP   duplicate pid={cpid}: closed previous connection "
                                     f"{replaced[0]}:{replaced[1]} (use distinct PIDs/accounts on each device)")
                            break
                        except Exception:
                            continue
                except Exception as e:
                    emit(f"{now()} PRUDP   secure CONNECT parse/decrypt failed: {e}")
                response = struct.pack("<II", 4, (check_value + 1) & 0xFFFFFFFF)
                reply(TYPE_CONNECT, FLAG_ACK | FLAG_HAS_SIZE, 1, [(0, struct.pack("<I", neg))], response)
            else:
                reply(TYPE_CONNECT, FLAG_ACK | FLAG_HAS_SIZE, 1, [(0, struct.pack("<I", neg))], b"")
        elif flags & FLAG_ACK:
            pass  # pure ACK from the client
        else:
            # Reliable/unreliable packet that may require an ACK.
            if flags & FLAG_NEED_ACK:
                reply(ptype, FLAG_ACK, pkt["packet_id"], [])
            if ptype == TYPE_DATA:
                if flags & FLAG_RELIABLE:
                    self.fragments += pkt["payload"]
                    if len(self.fragments) > int(SERVER_CONFIG.get("max_fragments_bytes", 1024 * 1024)):
                        self.fragments = b""
                        raise ValueError("reliable NEX message too large")
                    if pkt["fragment_id"] == 0:
                        msg = self.fragments
                        emit(f"{now()} NEX<- message {len(msg)}B")
                        hexdump("  message", msg, 512)
                        self.fragments = b""
                        self.handle_nex(msg)
                elif pkt["payload"]:
                    emit(f"{now()} NEX<- unreliable {len(pkt['payload'])}B")
                    self.handle_nex(pkt["payload"])
            elif ptype == TYPE_PING:
                pass
            elif ptype == TYPE_DISCONNECT:
                emit(f"{now()} PRUDP  client disconnected")

    def send_nex(self, message):
        """Send one NEX RMC message as a reliable PRUDP DATA packet (assumed to fit in one fragment)."""
        if not self.client:
            return
        # Allocate the PRUDP packet id and write the frame under the same lock: notifications can be
        # pushed from another session's thread (e.g. a leaver notifying the host), and an out-of-order
        # packet id would make the client wait/retransmit before delivering it.
        with self.send_lock:
            packet_id = self.send_seq
            self.send_seq = (self.send_seq + 1) & 0xFFFF
            data = lite_encode(TYPE_DATA, FLAG_RELIABLE | FLAG_NEED_ACK | FLAG_HAS_SIZE,
                               self.client["type"], self.client["srv_port"],
                               self.client["type"], self.client["port"], packet_id, [], message, 0)
            ws_send(self.conn, 0x2, data)
        emit(f"{now()} NEX-> message {len(message)}B (seq {packet_id})")

    def handle_nex(self, message):
        req = rmc_request_decode(message)
        if not req or not req["request"]:
            emit(f"{now()} RMC   unparsed / non-request ({len(message)}B)")
            return
        record_stat("rmc_requests")
        emit(f"{now()} RMC<- protocol={req['protocol']} method={req['method']} call_id={req['call_id']} "
             f"body={len(req['body'])}B")
        hexdump("  body", req["body"], 256)
        if not _HAVE_NEX:
            emit(f"{now()} ! NintendoClients/deps missing: {_NEX_IMPORT_ERROR}")
            return
        try:
            self.dispatch_nex(req)
        except Exception as e:
            record_stat("rmc_errors")
            import traceback
            emit(f"{now()} RMC   handler error for protocol={req['protocol']} method={req['method']}: {e}")
            emit(traceback.format_exc())

    def send_result(self, req, body=b""):
        resp = rmc_response(req["protocol"], req["method"], req["call_id"], body)
        self.send_nex(resp)

    def send_request(self, protocol, method, body, label=""):
        """Send a server-initiated RMC request (e.g. Notification, InitiateProbe) to this client."""
        global NEXT_RMC_CALL
        with LOCK:
            call_id = NEXT_RMC_CALL
            NEXT_RMC_CALL += 1
        proto = protocol if protocol < 0x80 else 0x7F
        if protocol < 0x80:
            head = struct.pack("<BBII", proto | 0x80, 0, 0, 0)  # placeholder, rewritten below
            head = struct.pack("<B", proto | 0x80)
        else:
            head = struct.pack("<BH", 0x7F | 0x80, protocol)
        inner = head + struct.pack("<II", call_id, method) + body
        emit(f"{now()} REQ-> {label} protocol={protocol} method={method} call={call_id} body={len(body)}B")
        self.send_nex(struct.pack("<I", len(inner)) + inner)
        return call_id

    def send_notification(self, kind, source_pid, param1=0, param2=0, text="", param3=0):
        """Push Notification::ProcessNotificationEvent (protocol 0xE method 1) to the client."""
        s = self.settings
        ev = nex_notification.NotificationEvent()
        ev.pid = source_pid
        ev.type = kind
        ev.param1 = param1
        ev.param2 = param2
        ev.text = text
        ev.param3 = param3
        ev.map = {}
        out = nex_streams.StreamOut(s)
        out.add(ev)
        call_id = self.send_request(0x0E, 1, out.get(),
                                    f"NOTIF kind={kind} source={source_pid} p1={param1} p2={param2} p3={param3}")
        return call_id

    def close_connection(self):
        """Forcibly disconnect this client (admin kick/ban); the session thread cleans up on exit."""
        self.kicked = True
        try:
            ws_send(self.conn, 0x8, b"")
        except OSError:
            pass
        for fn in ("shutdown", "close"):
            try:
                getattr(self.conn, fn)()
            except OSError:
                pass

    def cleanup(self):
        if self.pid is None:
            return
        pid = self.pid
        notifications = []
        with LOCK:
            if CONNECTIONS.get(pid) is self:
                del CONNECTIONS[pid]
            # A disconnected player must not leave stale rooms behind: owner/host migrates to a remaining
            # participant, or the room is removed when empty. Every remaining player is notified (not only the
            # new owner), otherwise the others can be left stuck on the room screen.
            room_infos = []
            for gid in list(MATCH_PARTICIPANTS.keys()):
                if pid not in (MATCH_PARTICIPANTS.get(gid) or []):
                    continue
                info = _remove_room_participant(gid, pid)
                room_infos.append(info)
                if info["dissolved"]:
                    emit(f"{now()} MM    room gid={gid} closed ({info['reason']}); remaining={info['remaining']}")
                else:
                    emit(f"{now()} MM    pid={pid} removed from room gid={gid}; remaining={info['remaining']}")
            try:
                ensure_store().audit("system", "disconnect", str(pid), "session closed")
            except Exception:
                pass
        for info in room_infos:
            if not info.get("was_member"):
                continue
            host_msg = "El host ha salido; la sala sigue abierta" if info.get("host_changed") else ""
            _notify_room_leave(self, info, kind=NOTIF_PARTICIPANT_DISCONNECTED, message=host_msg,
                               include_leaver=False, include_leaver_for_dissolve=False)
        emit(f"{now()} NEX   session closed pid={pid}")

    def dispatch_nex(self, req):
        proto, method, body = req["protocol"], req["method"], req["body"]
        if proto == 10 and method == 6:
            return self._auth_ticket_with_param(req)
        if proto == 10:
            return self._auth(req)
        if proto == 11:
            return self._secure(req)
        if proto == 0x7A:
            return self._ranking2(req)
        if proto == 0x73:
            return self._datastore(req)
        if proto == 0x6D:
            return self._matchmake_ext(req)
        if proto == 0x15:
            return self._matchmaking(req)
        if proto == 0x32:
            return self._matchmaking_ext(req)
        if proto == 0x78:
            return self._referee(req)
        if proto in (0x65, 0x66):
            return self._friends(req)
        if proto == 0x3:
            return self._nattraversal(req)
        if proto == 0x17:
            return self._messaging(req)
        if proto == 0x1B:
            return self._message_delivery(req)
        record_unhandled(proto, method)
        hexdump("  unhandled body", body, 512)
        self.send_nex(rmc_error_response(proto, method, req["call_id"], 0x80010002))

    def _auth(self, req):
        s, method, body = self.settings, req["method"], req["body"]
        st = nex_streams.StreamIn(body, s)
        out = nex_streams.StreamOut(s)
        if method == 4:  # GetPid(username) -> pid
            username = st.string()
            if username.isdigit():
                pid = int(username)
            else:
                acct = ensure_store().get_account_by_username(username)
                pid = acct["pid"] if acct else 1311862289879068560
            out.pid(pid)
        elif method == 5:  # GetName(pid) -> string
            pid = st.pid()
            acct = ensure_store().get_account(pid)
            out.string((acct["nickname"] if acct else str(pid))[:31])
        else:
            emit(f"{now()} AUTH  unhandled method {method}")
            self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
            return
        self.send_result(req, out.get())

    def _auth_ticket_with_param(self, req):
        # Authentication::ValidateAndRequestTicketWithParam -> Kerberos ticket + secure station.
        s = self.settings
        st = nex_streams.StreamIn(req["body"], s)
        param = st.extract(nex_auth.ValidateAndRequestTicketParam)
        try:
            pid = int(param.username)
        except Exception:
            pid = 0
        token = ""
        try:
            data_obj = param.data
            tok = getattr(data_obj, "token", "") or ""
            if isinstance(tok, (bytes, bytearray)):
                token = tok.decode("utf-8", "replace")
            elif isinstance(tok, str):
                token = tok
        except Exception:
            pass
        emit(f"{now()} AUTH  platform={param.platform} pid={pid} nex={param.nex_version} "
             f"client={param.client_version} data={type(param.data).__name__} token={len(token)}B")
        if pid <= 0:
            record_stat("auth_rejected")
            emit(f"{now()} AUTH  rejected invalid pid")
            self.send_nex(rmc_error_response(req["protocol"], req["method"], req["call_id"], 0x80010002))
            return
        if is_pid_banned(pid):
            record_stat("auth_rejected")
            emit(f"{now()} AUTH  rejected banned pid={pid}")
            self.send_nex(rmc_error_response(req["protocol"], req["method"], req["call_id"], 0x80010002))
            return
        store = ensure_store()
        acct = store.get_account(pid)
        require_accounts = bool(SERVER_CONFIG.get("require_accounts", False))
        if token:
            token_acct = store.verify_session(token)
            if token_acct is None or int(token_acct["pid"]) != int(pid):
                record_stat("auth_rejected")
                emit(f"{now()} AUTH  rejected invalid/expired token pid={pid}")
                self.send_nex(rmc_error_response(req["protocol"], req["method"], req["call_id"], 0x80010002))
                return
            acct = token_acct
        elif require_accounts:
            record_stat("auth_rejected")
            emit(f"{now()} AUTH  rejected pid={pid}: missing account token (require_accounts)")
            self.send_nex(rmc_error_response(req["protocol"], req["method"], req["call_id"], 0x80010002))
            return
        if require_accounts and acct is None:
            record_stat("auth_rejected")
            emit(f"{now()} AUTH  rejected unregistered pid={pid} (require_accounts)")
            self.send_nex(rmc_error_response(req["protocol"], req["method"], req["call_id"], 0x80010002))
            return
        if acct is not None:
            store.touch_account(pid)
            record_stat("auth_token_ok" if token else "auth_ok")
        max_players = int(SERVER_CONFIG.get("max_players", 0) or 0)
        if max_players > 0:
            with LOCK:
                online = len(CONNECTIONS)
            if online >= max_players and pid not in CONNECTIONS:
                record_stat("auth_rejected")
                emit(f"{now()} AUTH  rejected pid={pid}: server full ({online}/{max_players})")
                self.send_nex(rmc_error_response(req["protocol"], req["method"], req["call_id"], 0x80010002))
                return

        session_key = secrets.token_bytes(32)
        source_key = secrets.token_bytes(32)
        server_key = hashlib.md5(b"p4au-private-server").digest()
        internal = kerberos.ServerTicket()
        internal.timestamp = nex_common.DateTime.now()
        internal.source = pid
        internal.session_key = session_key
        ticket = kerberos.ClientTicket()
        ticket.session_key = session_key
        ticket.target = TARGET_PID
        ticket.internal = internal.encrypt(server_key, s)
        ticket_enc = ticket.encrypt(source_key, s)
        with LOCK:
            AUTH_SESSIONS.append((session_key, pid, s))
            if len(AUTH_SESSIONS) > 256:
                del AUTH_SESSIONS[:-128]
        SESSIONS[TARGET_PID] = (session_key, pid, s)
        record_stat("auth_ok")

        station = nex_common.StationURL(
            scheme="prudps", address=SERVER_ADDRESS, port=SERVER_PORT,
            PID=TARGET_PID, CID=1, type=2, sid=2, stream=10,
        )
        result = nex_auth.ValidateAndRequestTicketResult()
        result.pid = pid
        result.ticket = ticket_enc
        result.server_url = station
        result.server_time = nex_common.DateTime.now()
        result.server_name = str(SERVER_CONFIG.get("server_name", "p4au-private"))
        result.source_key = source_key.hex()
        out = nex_streams.StreamOut(s)
        out.add(result)
        self.send_result(req, out.get())

    def _secure(self, req):
        s, method, body = self.settings, req["method"], req["body"]
        st = nex_streams.StreamIn(body, s)
        out = nex_streams.StreamOut(s)
        if method in (1, 4):  # Register / RegisterEx(urls[, login_data])
            urls = st.list(st.stationurl)
            if method == 4:
                try:
                    st.anydata()
                except Exception as e:
                    emit(f"{now()} SEC   RegisterEx anydata parse: {e}")
            self.urls = urls
            emit(f"{now()} SEC   register method={method} urls={[str(u) for u in urls]}")
            public = nex_common.StationURL(
                scheme="prudp", address=SERVER_ADDRESS, port=SERVER_PORT,
                Pl=3, Tpt=2, type=2, sid=1, stream=10, CID=self.connection_id,
                PID=TARGET_PID, natf=0, natm=0, pmp=0, upnp=0,
            )
            out.result(nex_common.Result.success())
            out.u32(self.connection_id)
            out.stationurl(public)
        elif method == 2:  # RequestConnectionData(cid, pid)
            cid = st.u32()
            pid = st.pid()
            emit(f"{now()} SEC   request_connection_data cid={cid} pid={pid}")
            entries = []
            if pid == TARGET_PID:
                entries.append((nex_common.StationURL(
                    scheme="prudp", address=SERVER_ADDRESS, port=SERVER_PORT,
                    Pl=3, Tpt=2, type=2, sid=1, stream=10, CID=cid), cid))
            out.bool(True)
            out.list(entries, lambda e: (out.stationurl(e[0]), out.u32(e[1])))
        elif method == 3:  # RequestUrls(cid, pid)
            cid = st.u32()
            pid = st.pid()
            emit(f"{now()} SEC   request_urls cid={cid} pid={pid}")
            urls = [nex_common.StationURL(
                scheme="prudp", address=SERVER_ADDRESS, port=SERVER_PORT,
                Pl=3, Tpt=2, type=2, sid=1, stream=10, CID=self.connection_id, PID=TARGET_PID)]
            out.bool(True)
            out.list(urls, out.stationurl)
        elif method == 5:  # TestConnectivity
            pass
        elif method == 6:  # UpdateUrls
            urls = st.list(st.stationurl)
            emit(f"{now()} SEC   update_urls {[str(u) for u in urls]}")
        elif method == 7:  # ReplaceUrl
            a, b = st.stationurl(), st.stationurl()
            emit(f"{now()} SEC   replace_url {a} -> {b}")
        elif method == 8:  # SendReport
            rid = st.u32()
            data = st.qbuffer()
            emit(f"{now()} SEC   send_report id={rid} {len(data)}B {data.hex()}")
        else:
            emit(f"{now()} SEC   unhandled method {method}")
            self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
            return
        self.send_result(req, out.get())


def _make_ranking_common(row):
    data = nex_ranking2.Ranking2CommonData()
    data.username = str(row.get("username") or "player")[:64]
    data.mii = bytes(row.get("mii") or b"")
    data.binary_data = bytes(row.get("binary_data") or b"")
    return data


def make_ranking_info(rows, unique_id=0, season=1, lowest_rank=None):
    info = nex_ranking2.Ranking2Info()
    data = []
    for idx, row in enumerate(rows):
        rd = nex_ranking2.Ranking2RankData()
        rd.misc = int(row.get("misc", 0) or 0)
        rd.unique_id = int(unique_id or row.get("unique_id", 0) or 0)
        rd.pid = int(row.get("pid", 0) or 0)
        rd.rank = int(row.get("rank", idx + 1) or idx + 1)
        rd.score = int(row.get("score", 0) or 0)
        rd.common_data = _make_ranking_common(row)
        data.append(rd)
    info.data = data
    info.lowest_rank = int(lowest_rank if lowest_rank is not None else len(data))
    info.num_entries = int(rows[0].get("total_entries", len(rows)) if rows else 0)
    info.season = int(season)
    return info


def make_ranking_chart(index=0):
    ci = nex_ranking2.Ranking2ChartInfo()
    ci.create_time = nex_common.DateTime.now()
    ci.index = int(index)
    ci.category = int(index)
    ci.season = 1
    ci.bins_size = 10
    ci.sampling_rate = 100
    ci.score_order = True
    ci.estimate_length = 0
    ci.estimate_highest_score = 0
    ci.estimate_lowest_score = 0
    ci.estimate_median_score = 0
    ci.estimate_average_score = 0.0
    ci.highest_bins_score = 0
    ci.lowest_bins_score = 0
    ci.bins_width = 0
    ci.attribute1 = 0
    ci.attribute2 = 0
    ci.quantities = [0] * max(1, int(ci.bins_size))
    return ci


def _ranking2(self, req):
    s, method, body = self.settings, req["method"], req["body"]
    st = nex_streams.StreamIn(body, s)
    out = nex_streams.StreamOut(s)
    store = ensure_store()
    try:
        if method == 1:  # PutScore(list<Ranking2ScoreData>, unique_id)
            scores = st.list(nex_ranking2.Ranking2ScoreData)
            uid = st.u64()
            pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
            for sc in scores:
                store.ranking_put_score(pid, uid, sc.category, sc.score, sc.misc)
            emit(f"{now()} RANK2 put_score pid={pid} uid={uid} n={len(scores)} "
                 f"scores={[(sc.category, sc.score) for sc in scores]}")
        elif method == 2:  # GetCommonData(option_flags, pid, unique_id)
            flags = st.u32()
            pid = st.pid()
            uid = st.u64()
            if not pid:
                pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
            emit(f"{now()} RANK2 get_common_data flags={flags} pid={pid} uid={uid}")
            out.add(_make_ranking_common(store.ranking_common(pid, uid)))
        elif method == 3:  # PutCommonData(Ranking2CommonData, unique_id)
            data = st.extract(nex_ranking2.Ranking2CommonData)
            uid = st.u64()
            pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
            mii = data.mii if isinstance(data.mii, (bytes, bytearray)) else b""
            binary = data.binary_data if isinstance(data.binary_data, (bytes, bytearray)) else b""
            store.ranking_set_common(pid, uid, data.username, bytes(mii), bytes(binary))
            emit(f"{now()} RANK2 put_common_data pid={pid} uid={uid} name={data.username!r} "
                 f"mii={len(mii)}B data={len(binary)}B")
        elif method == 4:  # DeleteCommonData(unique_id)
            uid = st.u64()
            pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
            store.ranking_delete_common(pid, uid)
            emit(f"{now()} RANK2 delete_common_data pid={pid} uid={uid}")
        elif method == 5:  # GetRanking(Ranking2GetParam)
            param = st.extract(nex_ranking2.Ranking2GetParam)
            offset = max(0, int(param.offset or 0))
            count = max(0, min(int(param.count or 100), 1000))
            mode = int(param.mode)
            self_pid = int(param.pid or self.pid or
                           (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID))
            all_rows = store.ranking_get_scores(param.category, param.unique_id, limit=100000)
            if mode == 3:  # FRIENDS: caller and accepted friends from the persistent friend graph.
                allowed = set(store.friend_pids(self_pid)) | {self_pid}
                all_rows = [r for r in all_rows if int(r["pid"]) in allowed]
            for idx, row in enumerate(all_rows):
                row["rank"] = idx + 1
            total = len(all_rows)
            if mode == 1:  # GLOBAL_AROUND_SELF: a window centred on the caller's own entry.
                own_idx = next((i for i, r in enumerate(all_rows) if int(r["pid"]) == self_pid), None)
                if own_idx is None:
                    start = offset
                else:
                    start = max(0, min(own_idx - count // 2, max(0, total - count)))
                rows = all_rows[start:start + count]
                offset_used = start
            else:
                rows = all_rows[offset:offset + count]
                offset_used = offset
            info = make_ranking_info(rows, param.unique_id, season=1, lowest_rank=total)
            info.num_entries = total
            emit(f"{now()} RANK2 get_ranking pid={self_pid} cat={param.category} uid={param.unique_id} "
                 f"mode={mode} offset={offset_used} count={count} sort={param.sort_flags} "
                 f"opt={param.option_flags} -> {len(rows)}/{total}")
            out.add(info)
        elif method == 6:  # GetRankingByPrincipalId(param, pids)
            param = st.extract(nex_ranking2.Ranking2GetByListParam)
            pids = [int(p) for p in st.list(st.pid)]
            all_rows = store.ranking_get_scores(param.category, 0, limit=100000)
            for idx, row in enumerate(all_rows):
                row["rank"] = idx + 1
            by_pid = {int(r["pid"]): r for r in all_rows}
            ordered = [by_pid[p] for p in pids if p in by_pid]
            offset = max(0, int(param.offset or 0))
            length = max(0, min(int(param.length or len(ordered)), 1000))
            selected = ordered[offset:offset + length]
            all_count = len(all_rows)
            info = make_ranking_info(selected, 0, season=1, lowest_rank=all_count)
            info.num_entries = all_count
            emit(f"{now()} RANK2 get_ranking_by_pid cat={param.category} pids={pids} "
                 f"offset={offset} length={length} -> {len(selected)}/{all_count}")
            out.add(info)
        elif method == 7:  # GetCategorySetting(category)
            category = st.u32()
            setting = nex_ranking2.Ranking2CategorySetting()
            setting.min_score = 0
            setting.max_score = 0xFFFFFFFF
            setting.lowest_rank = 100000
            setting.reset_month = 1
            setting.reset_day = 1
            setting.reset_hour = 0
            setting.reset_mode = 0
            setting.max_seasons_to_go_back = 0
            setting.score_order = True
            emit(f"{now()} RANK2 get_category_setting category={category}")
            out.add(setting)
        elif method == 8:  # GetRankingChart(Ranking2ChartInfoInput)
            inp = st.extract(nex_ranking2.Ranking2ChartInfoInput)
            emit(f"{now()} RANK2 get_ranking_chart index={inp.chart_index} seasons={inp.seasons_to_go_back}")
            out.add(make_ranking_chart(inp.chart_index))
        elif method == 9:  # GetRankingCharts(list<Ranking2ChartInfoInput>)
            inputs = st.list(nex_ranking2.Ranking2ChartInfoInput)
            emit(f"{now()} RANK2 get_ranking_charts n={len(inputs)}")
            charts = [make_ranking_chart(i.chart_index) for i in inputs]
            out.list(charts, out.add)
        elif method == 10:  # GetEstimateScoreRank(Ranking2EstimateScoreRankInput)
            inp = st.extract(nex_ranking2.Ranking2EstimateScoreRankInput)
            rows = store.ranking_get_scores(inp.category, 0, limit=10000)
            rank = 1 + sum(1 for r in rows if int(r.get("score", 0)) > int(inp.score))
            result = nex_ranking2.Ranking2EstimateScoreRankOutput()
            result.rank = rank
            result.length = len(rows)
            result.score = int(inp.score)
            result.category = int(inp.category)
            result.season = 1
            result.sampling_rate = 100
            emit(f"{now()} RANK2 estimate_score_rank cat={inp.category} score={inp.score} rank={rank}/{len(rows)}")
            out.add(result)
        else:
            emit(f"{now()} RANK2 unhandled method={method} body={body.hex()}")
            self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
            return
    except Exception as e:
        import traceback
        emit(f"{now()} RANK2 error method={method}: {e}")
        emit(traceback.format_exc())
        self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
        return
    self.send_result(req, out.get())


def _meta_binary_bytes(info):
    """meta_binary is stored as a hex string in the SQLite JSON; tolerate old str/bytes entries too."""
    mb = info.get("meta_binary", "")
    if isinstance(mb, (bytes, bytearray)):
        return bytes(mb)
    if isinstance(mb, str):
        if not mb:
            return b""
        try:
            return bytes.fromhex(mb)
        except ValueError:
            return mb.encode("utf-8")
    return b""


def _store_meta_binary(data, info):
    info["meta_binary"] = bytes(data or b"").hex()


def _latest_persisted(owner_id, persistence_id):
    with LOCK:
        matches = [did for did, meta in DATASTORE_META.items()
                   if not meta.get("pending")
                   and int(meta.get("persistence_id", 0) or 0) == int(persistence_id)
                   and int(meta.get("owner", 0) or 0) == int(owner_id)]
    return max(matches) if matches else 0


def make_ds_meta(did):
    now = nex_common.DateTime.now()
    meta = nex_datastore.DataStoreMetaInfo()
    meta.data_id = did
    info = DATASTORE_META.get(did, {})
    meta.owner_id = int(info.get("owner", TARGET_PID) or TARGET_PID)
    meta.size = len(DATASTORE.get(did, b""))
    meta.name = info.get("name", "dcode")
    meta.data_type = info.get("data_type", 0)
    meta.meta_binary = _meta_binary_bytes(info)
    meta.permission = nex_datastore.DataStorePermission()
    meta.permission.permission = 0
    meta.permission.recipients = []
    meta.delete_permission = nex_datastore.DataStorePermission()
    meta.delete_permission.permission = 3
    meta.delete_permission.recipients = []
    meta.create_time = now
    meta.update_time = now
    meta.period = info.get("period", 90)
    meta.status = 0
    meta.referred_count = 0
    meta.refer_data_id = 0
    meta.flag = info.get("flag", 0)
    meta.referred_time = now
    meta.expire_time = nex_common.DateTime.future()
    meta.tags = []
    meta.ratings = []
    return meta


def make_empty_ds_meta():
    now = nex_common.DateTime.now()
    meta = nex_datastore.DataStoreMetaInfo()
    meta.data_id = 0
    meta.owner_id = 0
    meta.size = 0
    meta.name = ""
    meta.data_type = 0
    meta.meta_binary = b""
    meta.permission = nex_datastore.DataStorePermission()
    meta.permission.permission = 0
    meta.permission.recipients = []
    meta.delete_permission = nex_datastore.DataStorePermission()
    meta.delete_permission.permission = 0
    meta.delete_permission.recipients = []
    meta.create_time = now
    meta.update_time = now
    meta.period = 0
    meta.status = 0
    meta.referred_count = 0
    meta.refer_data_id = 0
    meta.flag = 0
    meta.referred_time = now
    meta.expire_time = now
    meta.tags = []
    meta.ratings = []
    return meta


def _datastore(self, req):
    global NEXT_DATA_ID
    s, method, body = self.settings, req["method"], req["body"]
    st = nex_streams.StreamIn(body, s)
    out = nex_streams.StreamOut(s)
    # No explicit :port: the runtime's NX_NET_DNS override appends the port when the game resolves the host
    # (the same way the authentication hostname works). Putting :8443 here made the game build a bad URL.
    host = "p4au.private"
    if method == 24:  # PreparePostObject(DataStorePreparePostParam) -> DataStoreReqPostInfo
        param = st.extract(nex_datastore.DataStorePreparePostParam)
        owner_pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
        max_bytes = int(SERVER_CONFIG.get("max_datastore_object_bytes", 16 * 1024 * 1024) or 0)
        max_objects = int(SERVER_CONFIG.get("max_datastore_objects", 2000) or 0)
        if max_bytes > 0 and int(param.size or 0) > max_bytes:
            emit(f"{now()} DS    prepare_post rejected: size {param.size} > quota {max_bytes}")
            self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80690002))
            return
        pers = param.persistence_init_param
        pers_id = int(getattr(pers, "persistence_id", 0) or 0)
        delete_last = bool(getattr(pers, "delete_last_object", False))
        with LOCK:
            _prune_pending_datastore_locked()
            if max_objects > 0 and len(DATASTORE_META) >= max_objects:
                emit(f"{now()} DS    prepare_post rejected: object quota {max_objects}")
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80690002))
                return
            data_id = NEXT_DATA_ID
            NEXT_DATA_ID += 1
            DATASTORE[data_id] = b""
            # Do not delete the previous object yet and do not persist this empty placeholder: it only replaces the
            # old slot when the upload finishes and CompletePostObject(success=True) arrives. A cancelled/failed
            # upload must leave the player's existing dcode/rank history intact.
            DATASTORE_META[data_id] = {
                "name": param.name, "size": param.size, "data_type": param.data_type,
                "owner": owner_pid,
                "persistence_id": pers_id,
                "period": param.period, "flag": param.flag,
                "meta_binary": "",
                "pending": True,
                "_pending_at": time.monotonic(),
                "delete_last": bool(pers_id and delete_last),
            }
            emit(f"{now()} DS    prepare_post id={data_id} size={param.size} name={param.name!r} "
                 f"type={param.data_type} period={param.period} persistence_id={pers_id} "
                 f"delete_last={delete_last} (pending)")
        info = nex_datastore.DataStoreReqPostInfo()
        info.data_id = data_id
        info.url = f"https://{host}/datastore/{data_id}"
        info.headers = []
        info.form = []
        info.root_ca_cert = b""
        out.add(info)
    elif method == 25:  # PrepareGetObject(DataStorePrepareGetParam) -> DataStoreReqGetInfo
        param = st.extract(nex_datastore.DataStorePrepareGetParam)
        data_id = param.data_id
        pt = param.persistence_target
        emit(f"{now()} DS    prepare_get data_id={data_id} lock={param.lock_id} "
             f"owner={pt.owner_id} persistence_id={pt.persistence_id} extra={param.extra_data}")
        if data_id == 0:
            # Resolve the latest persisted object for (owner, persistence slot).
            owner_id = int(pt.owner_id or 0) or int(self.pid or TARGET_PID)
            match = _latest_persisted(owner_id, int(pt.persistence_id))
            if not match:
                emit(f"{now()} DS    prepare_get: no persisted object -> NotFound")
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80690004))
                return
            data_id = match
        if data_id not in DATASTORE_META:
            emit(f"{now()} DS    prepare_get: id={data_id} unknown -> NotFound")
            self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80690004))
            return
        info = nex_datastore.DataStoreReqGetInfo()
        info.url = f"https://{host}/datastore/{data_id}"
        info.headers = []
        info.size = len(DATASTORE.get(data_id, b""))
        info.root_ca_cert = b""
        info.data_id = data_id
        emit(f"{now()} DS    prepare_get -> id={data_id} size={info.size} url={info.url}")
        out.add(info)
    elif method == 26:  # CompletePostObject(DataStoreCompletePostParam)
        param = st.extract(nex_datastore.DataStoreCompletePostParam)
        did = int(param.data_id)
        emit(f"{now()} DS    complete_post data_id={did} success={param.success} "
             f"stored={len(DATASTORE.get(did, b''))}B")
        if not param.success:
            remove_datastore_object(did)
        else:
            with LOCK:
                meta = DATASTORE_META.get(did)
                blob = DATASTORE.get(did, b"")
                expected = int((meta or {}).get("size", 0) or 0)
                uploaded = meta is not None and (not meta.get("pending") or meta.get("received") is not None
                                                  or expected <= 0)
                if meta is None:
                    emit(f"{now()} DS    complete_post: id={did} unknown -> ignored")
                elif not uploaded:
                    # The HTTP body never arrived: discard the pending placeholder and keep the old card/history.
                    DATASTORE_META.pop(did, None)
                    DATASTORE.pop(did, None)
                    emit(f"{now()} DS    complete_post: id={did} had no uploaded body -> kept previous object")
                else:
                    old_ids = []
                    pers_id = int(meta.get("persistence_id", 0) or 0)
                    owner = int(meta.get("owner", 0) or 0)
                    if pers_id and meta.get("delete_last"):
                        old_ids = [oid for oid, m in DATASTORE_META.items()
                                   if oid != did and int(m.get("persistence_id", 0) or 0) == pers_id
                                   and int(m.get("owner", 0) or 0) == owner]
                    clean = _ds_meta_for_db(meta)
                    try:
                        # Atomic replace in SQLite: save the new object and remove the old slot in one transaction.
                        ensure_store().save_datastore_object(did, clean, blob, delete_ids=old_ids)
                    except Exception as e:
                        emit(f"{now()} DS    complete_post persist error: {e}; keeping previous object")
                        DATASTORE_META.pop(did, None)
                        DATASTORE.pop(did, None)
                    else:
                        DATASTORE_META[did] = clean
                        DATASTORE[did] = blob
                        for oid in old_ids:
                            DATASTORE_META.pop(oid, None)
                            DATASTORE.pop(oid, None)
                        emit(f"{now()} DS    complete_post replaced slot owner={owner} persistence_id={pers_id} "
                             f"old={old_ids}")
                        if clean.get("name") == "dcode":
                            if not owner:
                                owner = int(self.pid or TARGET_PID)
                            imported = ensure_store().ranking_import_dcode(owner, blob)
                            if imported:
                                emit(f"{now()} RANK2 import dcode owner={owner} categories={imported}")
    elif method == 4:  # DeleteObject(DataStorePrepareDeleteParam)
        try:
            param = st.extract(nex_datastore.DataStorePrepareDeleteParam)
            did = int(getattr(param, "data_id", 0) or 0)
        except Exception:
            did = int(st.u64())
        remove_datastore_object(did)
        emit(f"{now()} DS    delete object id={did}")
    elif method == 5:  # DeleteObjects(list<u64>)
        data_ids = st.list(st.u64)
        for did in data_ids:
            remove_datastore_object(int(did))
        emit(f"{now()} DS    delete objects ids={data_ids}")
    elif method == 8:  # GetMeta(DataStoreGetMetaParam) -> DataStoreMetaInfo
        param = st.extract(nex_datastore.DataStoreGetMetaParam)
        owner_id = int(param.persistence_target.owner_id or 0)
        pers_id = int(param.persistence_target.persistence_id)
        emit(f"{now()} DS    get_meta data_id={param.data_id} owner={owner_id} persistence_id={pers_id}")
        data_id = int(param.data_id or 0)
        if data_id == 0:
            # data_id 0 addresses the latest persisted object in (owner, persistence slot): P4AU asks
            # for persistence_id=2 after a ranked match (its win/rank data).
            data_id = _latest_persisted(owner_id or int(self.pid or TARGET_PID), pers_id)
        if data_id <= 0 or data_id not in DATASTORE_META:
            emit(f"{now()} DS    get_meta: no persisted object -> NotFound")
            self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80690004))
            return
        out.add(make_ds_meta(data_id))
    elif method == 21:  # PostMetaBinary(DataStorePreparePostParam) -> data_id
        # P4AU saves its ranked/PSR record after a match as a meta-binary object named "rank" in
        # persistence slot 2 (1024-byte meta_binary, zero-length object data).
        param = st.extract(nex_datastore.DataStorePreparePostParam)
        owner_pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
        pers = param.persistence_init_param
        pers_id = int(getattr(pers, "persistence_id", 0) or 0)
        mb = getattr(param, "meta_binary", b"")
        mb = bytes(mb) if isinstance(mb, (bytes, bytearray)) else b""
        old_ids = []
        with LOCK:
            if pers_id and bool(getattr(pers, "delete_last_object", False)):
                old_ids = [oid for oid, m in DATASTORE_META.items()
                           if int(m.get("persistence_id", 0) or 0) == pers_id
                           and int(m.get("owner", 0) or 0) == owner_pid]
            data_id = NEXT_DATA_ID
            NEXT_DATA_ID += 1
            meta = {
                "name": param.name, "size": 0, "data_type": param.data_type,
                "owner": owner_pid, "persistence_id": pers_id,
                "period": param.period, "flag": param.flag,
            }
            _store_meta_binary(mb, meta)
            persisted = False
            try:
                ensure_store().save_datastore_object(data_id, meta, b"", delete_ids=old_ids)
                persisted = True
            except Exception as e:
                emit(f"{now()} DS    post_meta_binary persist error: {e}")
            DATASTORE[data_id] = b""
            DATASTORE_META[data_id] = meta
            if persisted:
                for oid in old_ids:
                    DATASTORE_META.pop(oid, None)
                    DATASTORE.pop(oid, None)
        emit(f"{now()} DS    post_meta_binary id={data_id} name={param.name!r} owner={owner_pid} "
             f"persistence_id={pers_id} meta={len(mb)}B")
        out.u64(data_id)
    elif method == 41:  # PostMetaBinaryWithDataId(data_id, DataStorePreparePostParam)
        data_id = int(st.u64())
        param = st.extract(nex_datastore.DataStorePreparePostParam)
        owner_pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
        mb = getattr(param, "meta_binary", b"")
        mb = bytes(mb) if isinstance(mb, (bytes, bytearray)) else b""
        with LOCK:
            meta = DATASTORE_META.get(data_id)
            if meta is None:
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80690004))
                return
            meta["name"] = param.name
            meta["data_type"] = param.data_type
            meta["period"] = param.period
            meta["flag"] = param.flag
            _store_meta_binary(mb, meta)
            try:
                ensure_store().save_datastore_object(data_id, meta, DATASTORE.get(data_id, b""))
            except Exception as e:
                emit(f"{now()} DS    post_meta_binary_with_id persist error: {e}")
        emit(f"{now()} DS    post_meta_binary_with_id id={data_id} owner={owner_pid} meta={len(mb)}B")
    elif method == 38:  # ChangeMeta(DataStoreChangeMetaParam)
        param = st.extract(nex_datastore.DataStoreChangeMetaParam)
        with LOCK:
            meta = DATASTORE_META.get(int(param.data_id))
            if meta is None:
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80690004))
                return
            if param.name:
                meta["name"] = param.name
            meta["period"] = param.period
            meta["data_type"] = param.data_type
            mb = bytes(param.meta_binary) if isinstance(param.meta_binary, (bytes, bytearray)) else b""
            _store_meta_binary(mb, meta)
            try:
                ensure_store().save_datastore_object(int(param.data_id), meta, DATASTORE.get(int(param.data_id), b""))
            except Exception as e:
                emit(f"{now()} DS    change_meta persist error: {e}")
        emit(f"{now()} DS    change_meta id={param.data_id} name={param.name!r}")
    elif method == 9:  # GetMetas(data_ids, DataStoreGetMetaParam)
        data_ids = st.list(st.u64)
        param = st.extract(nex_datastore.DataStoreGetMetaParam)
        emit(f"{now()} DS    get_metas ids={data_ids}")
        infos = []
        results = []
        for did in data_ids:
            if int(did) in DATASTORE_META:
                infos.append(make_ds_meta(int(did)))
                results.append(nex_common.Result.success())
            else:
                infos.append(make_empty_ds_meta())
                results.append(nex_common.Result(0x80690004))
        out.list(infos, out.add)
        out.list(results, out.result)
    else:
        record_unhandled(0x73, method)
        emit(f"{now()} DS    unhandled method={method} body={body.hex()[:400]}")
        self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
        return
    self.send_result(req, out.get())


def _rule_fits(rule, value):
    return rule is None or (rule[0] <= int(value) <= rule[1])


def _parse_rule(text):
    if text is None:
        return None
    s = str(text).strip()
    if not s or len(s) > 40:
        return None
    lo, _, hi = s.partition(",")
    try:
        return int(lo), int(hi or lo)
    except ValueError:
        return None


def _criteria_matches(crit, sess, parts, joining=1):
    """True if an open matchmake session matches one MatchmakeSessionSearchCriteria."""
    if not bool(getattr(sess, "open_participation", True)):
        return False
    if not _rule_fits(_parse_rule(getattr(crit, "game_mode", "")), int(getattr(sess, "game_mode", 0) or 0)):
        return False
    if not _rule_fits(_parse_rule(getattr(crit, "matchmake_system", "")),
                      int(getattr(sess, "matchmake_system", 0) or 0)):
        return False
    if not _rule_fits(_parse_rule(getattr(crit, "min_participants", "")),
                      int(getattr(sess, "min_participants", 0) or 0)):
        return False
    if not _rule_fits(_parse_rule(getattr(crit, "max_participants", "")),
                      int(getattr(sess, "max_participants", 0) or 0)):
        return False
    s_attribs = list(getattr(sess, "attribs", []) or [])
    for i, text in enumerate(getattr(crit, "attribs", []) or []):
        rule = _parse_rule(text)
        if not _rule_fits(rule, s_attribs[i] if i < len(s_attribs) else 0):
            return False
    max_p = int(getattr(sess, "max_participants", 0) or 0)
    if max_p > 0 and len(parts) + max(int(joining), int(getattr(crit, "vacant_participants", 1) or 1)) > max_p:
        return False
    return True


def _matchmake_ext(self, req):
    global NEXT_GID
    s, method, body = self.settings, req["method"], req["body"]
    st = nex_streams.StreamIn(body, s)
    out = nex_streams.StreamOut(s)
    ok = True
    if method in (4, 5, 42, 43, 52, 53):  # Browse* -> list of MatchmakeSession
        try:
            crit = st.extract(nex_matchmaking.MatchmakeSessionSearchCriteria)
            emit(f"{now()} MMEXT browse method={method} game_mode={crit.game_mode!r} "
                 f"attribs={crit.attribs} max={crit.max_participants!r} system={crit.matchmake_system!r} "
                 f"vacant={crit.vacant_only} excl_pid={crit.exclude_non_host_pid}")
        except Exception as e:
            emit(f"{now()} MMEXT browse method={method}: criteria parse failed: {e} body={body.hex()}")
        with LOCK:
            sessions = list(MATCH_SESSIONS.values())
        out.list(sessions, out.add)
        if method in (5, 43, 53):
            urls = []
            for sess in sessions:
                gu = nex_matchmaking.GatheringURLs()
                gu.gid = sess.id
                gu.urls = [nex_common.StationURL(
                    scheme="prudp", address=SERVER_ADDRESS, port=SERVER_PORT, Pl=3, Tpt=2,
                    type=2, sid=1, stream=10, CID=1, PID=TARGET_PID)]
                urls.append(gu)
            out.list(urls, out.add)  # GatheringURLs list
    elif method in (1, 2):  # CloseParticipation / OpenParticipation(gid)
        gid = st.u32()
        with LOCK:
            sess = MATCH_SESSIONS.get(gid)
            if sess is not None:
                sess.open_participation = (method == 2)
        emit(f"{now()} MMEXT participation method={method} gid={gid}")
    elif method == 7:  # JoinMatchmakeSession(gid, message) -> session_key
        gid = st.u32()
        msg = st.string()
        pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
        with LOCK:
            sess = MATCH_SESSIONS.get(gid)
            if sess is None:
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010001))
                return
            parts = MATCH_PARTICIPANTS.setdefault(gid, [])
            if pid not in parts:
                parts.append(pid)
            sess.num_participants = len(parts)
            key = bytes(getattr(sess, "session_key", b"") or secrets.token_bytes(32))
            parts_snapshot = list(parts)
        record_stat("rooms_joined")
        emit(f"{now()} MMEXT join7 gid={gid} pid={pid} msg={msg!r} -> {parts_snapshot}")
        out.buffer(key)
        self.send_result(req, out.get())
        for target_pid in parts_snapshot:
            conn = CONNECTIONS.get(target_pid)
            if conn:
                try:
                    conn.send_notification(3001, pid, gid, pid, msg or "", len(parts_snapshot))
                except Exception:
                    pass
        return
    elif method == 8:  # ModifyCurrentGameAttribute(gid, attrib, value)
        gid, attrib, value = st.u32(), st.u32(), st.u32()
        with LOCK:
            sess = MATCH_SESSIONS.get(gid)
            if sess is not None and attrib < len(sess.attribs):
                sess.attribs[attrib] = value
        emit(f"{now()} MMEXT modify_attribute gid={gid} attrib={attrib} value={value}")
    elif method == 9:  # UpdateNotificationData(type, param1, param2, param3)
        ntype, p1, p2, p3 = st.u32(), st.pid(), st.pid(), st.string()
        emit(f"{now()} MMEXT update_notification_data type={ntype} p1={p1} p2={p2} p3={p3!r}")
    elif method in (10, 13):  # GetFriendNotificationData / List -> empty list
        emit(f"{now()} MMEXT get_friend_notification_data method={method}")
        out.list([], out.add)
    elif method == 11:  # UpdateApplicationBuffer(gid, buffer)
        gid = st.u32()
        buf = st.buffer()
        with LOCK:
            sess = MATCH_SESSIONS.get(gid)
            if sess is not None:
                sess.application_data = buf
        emit(f"{now()} MMEXT update_application_buffer gid={gid} len={len(buf)} data={buf.hex()[:160]}")
    elif method == 12:  # UpdateMatchmakeSessionAttribute(gid, attribs)
        gid = st.u32()
        attribs = st.list(st.u32)
        with LOCK:
            sess = MATCH_SESSIONS.get(gid)
            if sess is not None:
                sess.attribs = attribs
        emit(f"{now()} MMEXT update_attributes gid={gid} attribs={attribs}")
    elif method == 14:  # UpdateMatchmakeSession(gathering)
        new_sess = st.anydata()
        if isinstance(new_sess, nex_matchmaking.MatchmakeSession):
            with LOCK:
                old = MATCH_SESSIONS.get(new_sess.id)
                if old is not None:
                    for attr in ("description", "application_data", "attribs", "open_participation",
                                 "user_password", "max_participants", "min_participants", "flags",
                                 "game_mode", "option", "param"):
                        if hasattr(new_sess, attr):
                            setattr(old, attr, getattr(new_sess, attr))
        emit(f"{now()} MMEXT update_matchmake_session id={getattr(new_sess, 'id', 0)}")
    elif method == 16:  # GetPlayingSession(pids) -> empty list
        pids = st.list(st.pid)
        emit(f"{now()} MMEXT get_playing_session pids={pids} -> []")
        out.list([], out.add)
    elif method in (17, 18, 19, 20, 21, 22):
        # Community calls: accept and return empty ids/lists where the client expects one.
        emit(f"{now()} MMEXT community method={method} body={body.hex()[:120]}")
        if method in (17,):
            out.u32(0)
        elif method in (20, 21, 22):
            out.list([], out.add)
        elif method == 19:
            pass
    elif method == 24:  # GetMyBlockList -> list<pid>
        emit(f"{now()} MMEXT get_my_block_list")
        out.list([], out.pid)
    elif method in (25, 26):  # Add/RemoveToBlockList(list<pid>)
        pids = st.list(st.pid)
        emit(f"{now()} MMEXT block_list method={method} pids={pids}")
    elif method == 27:  # ClearMyBlockList
        emit(f"{now()} MMEXT clear_my_block_list")
    elif method == 28:  # ReportViolation(pid, username, code)
        target, username, code = st.pid(), st.string(), st.u32()
        emit(f"{now()} MMEXT report_violation pid={target} user={username!r} code={code}")
    elif method == 29:  # IsViolationUser() -> bool, score
        out.bool(False)
        out.u32(0)
    elif method == 34:  # UpdateProgressScore(gid, score)
        gid, score = st.u32(), st.u8()
        with LOCK:
            sess = MATCH_SESSIONS.get(gid)
            if sess is not None:
                sess.progress_score = score
        emit(f"{now()} MMEXT update_progress_score gid={gid} score={score}")
    elif method == 39:  # JoinMatchmakeSessionWithParam
        try:
            param = st.extract(nex_matchmaking.JoinMatchmakeSessionParam)
            pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
            emit(f"{now()} MMEXT join39 gid={param.gid} pid={pid} participants={param.participants} "
                 f"msg={param.join_message!r} num={param.num_participants} extra={param.extra_participants}")
            with LOCK:
                sess = MATCH_SESSIONS.get(param.gid)
                if sess is None:
                    emit(f"{now()} MMEXT join39: gid {param.gid} not found")
                    self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010001))
                    return
                parts = MATCH_PARTICIPANTS.setdefault(param.gid, [])
                max_p = int(getattr(sess, "max_participants", 0) or 0)
                if pid not in parts and max_p > 0 and len(parts) >= max_p:
                    emit(f"{now()} MMEXT join39 rejected: room full ({len(parts)}/{max_p})")
                    self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
                    return
                if pid not in parts:
                    parts.append(pid)
                sess.num_participants = len(parts)
                parts_snapshot = list(parts)
            record_stat("rooms_joined")
            emit(f"{now()} MMEXT join39 -> gid={sess.id} participants={parts_snapshot}")
            out.add(sess)
            self.send_result(req, out.get())
            # Notify everyone (including joiner) of the new participant, and tell the joiner about the others.
            for target_pid in parts_snapshot:
                conn = CONNECTIONS.get(target_pid)
                if conn:
                    conn.send_notification(3001, pid, sess.id, pid, param.join_message or "",
                                           len(parts_snapshot))
            for other in parts_snapshot:
                if other == pid:
                    continue
                if self.pid == pid:
                    self.send_notification(3001, other, sess.id, other, "", len(parts_snapshot))
            return
        except Exception as e:
            import traceback
            emit(f"{now()} MMEXT join39 failed: {e} body={body.hex()}")
            emit(traceback.format_exc())
            ok = False
    elif method in (6, 38):  # CreateMatchmakeSession / CreateMatchmakeSessionWithParam
        try:
            join_message = ""
            if method == 38:
                param = st.extract(nex_matchmaking.CreateMatchmakeSessionParam)
                join_message = getattr(param, "join_message", "") or ""
                sess = param.session
                emit(f"{now()} MMEXT create38 session desc={sess.description!r} owner={sess.owner} "
                     f"host={sess.host} min={sess.min_participants} max={sess.max_participants} "
                     f"policy={sess.participation_policy}/{sess.policy_argument} flags={sess.flags:#x} "
                     f"game_mode={sess.game_mode} attribs={sess.attribs} open={sess.open_participation} "
                     f"system={sess.matchmake_system} app={sess.application_data.hex()} n={sess.num_participants} "
                     f"option={sess.option} param={sess.param.param} user_pw={sess.user_password!r} "
                     f"refer={sess.refer_gid} codeword={sess.codeword!r} | add={param.additional_participants} "
                     f"gidcheck={param.gid_for_participation_check} opts={param.options} "
                     f"msg={param.join_message!r} num={param.num_participants}")
            else:
                sess = st.anydata()
                emit(f"{now()} MMEXT create6 session={type(sess).__name__} desc={getattr(sess,'description','')!r}")
            if not isinstance(sess, nex_matchmaking.MatchmakeSession):
                sess = nex_matchmaking.MatchmakeSession()
            pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
            if not SERVER_CONFIG.get("allow_new_rooms", True):
                emit(f"{now()} MMEXT create rejected: new rooms are disabled")
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
                return
            max_rooms = int(SERVER_CONFIG.get("max_rooms", 0) or 0)
            with LOCK:
                room_count = len(MATCH_SESSIONS)
            if max_rooms > 0 and room_count >= max_rooms:
                emit(f"{now()} MMEXT create rejected: room limit reached ({room_count}/{max_rooms})")
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
                return
            with LOCK:
                gid = NEXT_GID
                NEXT_GID += 1
                sess.id = gid
                sess.owner = pid
                sess.host = pid
                sess.num_participants = 1
                sess.started_time = nex_common.DateTime.now()
                sess.session_key = secrets.token_bytes(32)
                sess.progress_score = 100
                MATCH_SESSIONS[gid] = sess
                MATCH_PARTICIPANTS[gid] = [pid]
            record_stat("rooms_created")
            emit(f"{now()} MMEXT created room gid={gid} owner={sess.owner} host={sess.host} "
                 f"max={sess.max_participants} num={sess.num_participants}")
            out.add(sess)
            self.send_result(req, out.get())
            self.send_notification(3001, pid, gid, pid, join_message, 1)
            return
        except Exception as e:
            import traceback
            emit(f"{now()} MMEXT create method={method} parse failed: {e} body={body.hex()}")
            emit(traceback.format_exc())
            ok = False
    elif method == 48:  # FindMatchmakeSessionByGatheringId(list<gid>) -> list<MatchmakeSession>
        gids = st.list(st.u32)
        with LOCK:
            sessions = [MATCH_SESSIONS[g] for g in gids if g in MATCH_SESSIONS]
        emit(f"{now()} MMEXT find_sessions gids={gids} -> {len(sessions)}")
        out.list(sessions, out.add)
    elif method in (41, 49):  # FindMatchmakeSessionByGatheringIdDetail / SingleGatheringId(gid)
        gid = st.u32()
        with LOCK:
            sess = MATCH_SESSIONS.get(gid)
            if sess is not None:
                out.add(sess)
        emit(f"{now()} MMEXT find_session method={method} gid={gid}")
        if sess is None:
            self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010001))
            return
    elif method == 50:  # FindMatchmakeSessionByOwner(pid, range)
        owner_pid = st.pid()
        try:
            st.extract(nex_matchmaking.ResultRange)
        except Exception:
            pass
        with LOCK:
            sessions = [s for s in MATCH_SESSIONS.values() if int(getattr(s, "owner", 0) or 0) == int(owner_pid)]
        emit(f"{now()} MMEXT find_by_owner pid={owner_pid} -> {len(sessions)}")
        out.list(sessions, out.add)
    elif method == 51:  # FindMatchmakeSessionByParticipant(param) -> list<FindMatchmakeSessionByParticipantResult>
        try:
            st.anydata()
        except Exception:
            pass
        emit(f"{now()} MMEXT find_by_participant")
        out.list([], out.add)
    elif method == 44:  # UpdateMatchmakeSessionPart
        st.anydata()
        emit(f"{now()} MMEXT update_matchmake_session_part")
    elif method == 45:  # RequestMatchmaking(param) -> request_id
        st.anydata()
        out.u64(int(time.time() * 1000) & 0xFFFFFFFFFFFFFFFF)
        emit(f"{now()} MMEXT request_matchmaking -> stub")
    elif method in (46, 47):  # WithdrawMatchmaking / All
        if method == 46:
            st.u64()
        pid = self.pid
        removed = []
        with LOCK:
            for gid in list(MATCH_PARTICIPANTS.keys()):
                parts = MATCH_PARTICIPANTS.get(gid) or []
                sess = MATCH_SESSIONS.get(gid)
                if pid in parts and sess is not None and bool(getattr(sess, "ranked", False)):
                    removed.append(_remove_room_participant(gid, pid))
        for info in removed:
            if info.get("was_member"):
                _notify_room_leave(self, info, kind=NOTIF_PARTICIPATION_CANCELLED,
                                   include_leaver=False, include_leaver_for_dissolve=False)
        emit(f"{now()} MMEXT withdraw_matchmaking method={method} removed={len(removed)}")
    elif method == 40:  # AutoMatchmakeWithParamPostpone(AutoMatchmakeParam) -> MatchmakeSession
        # P4AU's "Combate clasificatorio": find an open ranked session matching the search criteria
        # (game_mode=0, attribs), join it and return it; otherwise open a new one owned by this player.
        # The same call is repeated while searching, so a player already in a session gets that session back.
        try:
            param = st.extract(nex_matchmaking.AutoMatchmakeParam)
        except Exception as e:
            emit(f"{now()} MMEXT ranked parse failed: {e} body={body.hex()[:200]}")
            self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
            return
        pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
        tmpl = param.session
        criteria = list(getattr(param, "search_criteria", []) or [])
        targets = list(getattr(param, "target_gids", []) or [])
        joining = max(int(getattr(param, "num_participants", 0) or 1),
                      1 + len(getattr(param, "participants", []) or []))
        join_msg = getattr(param, "join_message", "") or ""
        notifications = []
        action = "waiting"
        with LOCK:
            existing_gid = None
            for gid, parts in MATCH_PARTICIPANTS.items():
                if pid in parts:
                    existing_gid = gid
                    break
            if existing_gid is not None and existing_gid not in MATCH_SESSIONS:
                existing_gid = None
            if existing_gid is not None:
                gid = existing_gid
                sess = MATCH_SESSIONS[gid]
                parts = list(MATCH_PARTICIPANTS.get(gid, []))
                sess.num_participants = len(parts)
            else:
                candidate_gid = None
                for cgid, cand in list(MATCH_SESSIONS.items()):
                    cparts = list(MATCH_PARTICIPANTS.get(cgid, []))
                    if pid in cparts or not bool(getattr(cand, "open_participation", True)):
                        continue
                    cmax = int(getattr(cand, "max_participants", 0) or 0)
                    if cmax > 0 and len(cparts) + joining > cmax:
                        continue
                    if targets and cgid not in targets:
                        continue
                    if criteria:
                        if not any(_criteria_matches(c, cand, cparts, joining) for c in criteria):
                            continue
                    else:
                        if int(getattr(cand, "game_mode", 0) or 0) != int(getattr(tmpl, "game_mode", 0) or 0):
                            continue
                    candidate_gid = cgid
                    break
                if candidate_gid is not None:
                    gid = candidate_gid
                    sess = MATCH_SESSIONS[gid]
                    parts = MATCH_PARTICIPANTS.setdefault(gid, [])
                    if pid not in parts:
                        parts.append(pid)
                    sess.num_participants = len(parts)
                    sess.ranked = True
                    action = "joined"
                    count = len(parts)
                    for target_pid in list(parts):
                        notifications.append((target_pid, NOTIF_PARTICIPANT_JOINED, pid, gid, pid, join_msg, count))
                    for other in list(parts):
                        if other != pid:
                            notifications.append((pid, NOTIF_PARTICIPANT_JOINED, other, gid, other, "", count))
                else:
                    sess = tmpl
                    gid = NEXT_GID
                    NEXT_GID += 1
                    sess.id = gid
                    sess.owner = pid
                    sess.host = pid
                    sess.num_participants = 1
                    sess.started_time = nex_common.DateTime.now()
                    sess.session_key = secrets.token_bytes(32)
                    sess.progress_score = 100
                    sess.open_participation = True
                    sess.ranked = True
                    if not int(getattr(sess, "min_participants", 0) or 0):
                        sess.min_participants = 1
                    if not int(getattr(sess, "max_participants", 0) or 0):
                        sess.max_participants = 2
                    MATCH_SESSIONS[gid] = sess
                    MATCH_PARTICIPANTS[gid] = [pid]
                    parts = [pid]
                    action = "created"
                    notifications.append((pid, NOTIF_PARTICIPANT_JOINED, pid, gid, pid, join_msg, 1))
                    record_stat("rooms_created")
            # Serialize the response and the 3001 notifications under LOCK: with two clients searching at
            # the same instant, the joiner's thread could otherwise send its 3001 to the creator before
            # the creator's own method-40 response went out, hiding the "opponent found" prompt.
            emit(f"{now()} MMEXT ranked pid={pid} action={action} gid={gid} parts={parts} "
                 f"mode={getattr(sess, 'game_mode', 0)} attribs={getattr(sess, 'attribs', [])}")
            out.add(sess)
            self.send_result(req, out.get())
            for target_pid, kind, source, ngid, p2, text, p3 in notifications:
                target = CONNECTIONS.get(target_pid)
                if target is None and target_pid == pid:
                    target = self
                if target is not None:
                    try:
                        target.send_notification(kind, source, ngid, p2, text, p3)
                    except Exception as e:
                        emit(f"{now()} MMEXT ranked notify to pid={target_pid} failed: {e}")
            return
    elif method in (3, 15, 33, 36, 37):  # postponed/auto-match/password helpers (other variants)
        emit(f"{now()} MMEXT method={method} body={body.hex()[:200]}")
        if method in (3, 15, 33):
            try:
                out.add(nex_matchmaking.MatchmakeSession())
            except Exception:
                pass
        elif method == 36:
            out.string("")
    else:
        record_unhandled(0x6D, method)
        emit(f"{now()} MMEXT unhandled method={method} body={body.hex()}")
        ok = False
    if not ok:
        self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
        return
    self.send_result(req, out.get())


def make_participant_url(conn, pid):
    ip = conn.public_ip or conn.peer_ip
    port = conn.public_port or 0
    # RVCID must be the connection id we returned in Secure Connection Register: the game uses that value
    # in its own probe station URLs and looks peers up by the RVCID from this URL.
    url = (f"prudp:/address={ip};port={port};Pl=3;Tpt=2;"
           f"natf={conn.natf};natm={conn.natm};pmp=0;sid=30;upnp=0;"
           f"type=2;PID={pid};RVCID={conn.connection_id}")
    return nex_common.StationURL.parse(url)


def _message_targets(conn, msg):
    """Resolve the recipients of a UserMessage (PRINCIPAL pid or GATHERING gid)."""
    rec = getattr(msg, "recipient", None)
    if rec is None:
        return []
    rtype = int(getattr(rec, "type", 0) or 0)
    if rtype == 2:  # GATHERING: every participant of the room (sender included so it renders its own message too)
        gid = int(getattr(rec, "gid", 0) or 0)
        with LOCK:
            return list(MATCH_PARTICIPANTS.get(gid, []))
    if rtype == 1:  # PRINCIPAL: one player
        pid = int(getattr(rec, "pid", 0) or 0)
        return [pid] if pid else ([conn.pid] if conn.pid else [])
    return []


def _prepare_user_message(conn, msg):
    """Fill server-owned fields of a chat/quick message before relaying it to other clients."""
    sender = conn.pid or int(getattr(msg, "sender", 0) or 0)
    if sender:
        msg.sender = sender
    if not getattr(msg, "sender_name", ""):
        acct = None
        try:
            acct = ensure_store().get_account(sender) if sender else None
        except Exception:
            acct = None
        name = ""
        if acct:
            name = str(acct.get("nickname") or acct.get("username") or "")
        msg.sender_name = (name or str(sender))[:31] if sender else ""
    rt = getattr(msg, "reception_time", None)
    if rt is None or (hasattr(rt, "value") and int(rt.value()) == 0):
        msg.reception_time = nex_common.DateTime.now()
    return msg


def _relay_user_message(conn, msg, label="MSGDELIVER"):
    """Relay a Messaging/MessageDelivery UserMessage to its online recipients.

    P4AU's lobby quick messages are MessageDelivery::DeliverMessage (protocol 0x1B method 1) carrying a
    BinaryMessage whose body is the localized quick-message code ("^t:00", ...). The receiving client
    listens for the same server->client MessageDelivery::DeliverMessage call; we therefore forward the
    normalized message unchanged to every participant of the target gathering (including the sender so
    its own chat log gets the entry). Returns the list of recipient PIDs we actually pushed to.
    """
    _prepare_user_message(conn, msg)
    targets = _message_targets(conn, msg)
    rec = getattr(msg, "recipient", None)
    gid = int(getattr(rec, "gid", 0) or 0) if rec is not None else 0
    rtype = int(getattr(rec, "type", 0) or 0) if rec is not None else 0
    body_desc = ""
    if isinstance(msg, nex_messaging.TextMessage):
        body_desc = repr(getattr(msg, "body", "")[:80])
    elif isinstance(msg, nex_messaging.BinaryMessage):
        body_desc = getattr(msg, "body", b"")[:64].hex()
    emit(f"{now()} MSG   {label} sender={getattr(msg, 'sender', 0)} name={getattr(msg, 'sender_name', '')!r} "
         f"type={rtype} gid={gid} pid={getattr(rec, 'pid', 0) if rec is not None else 0} "
         f"class={type(msg).__name__} flags={getattr(msg, 'flags', 0)} body={body_desc} -> {targets}")
    delivered = []
    for target_pid in targets:
        target = CONNECTIONS.get(target_pid)
        if target is None:
            if target_pid == getattr(conn, "pid", None):
                target = conn
            else:
                continue
        try:
            if target is conn:
                out = nex_streams.StreamOut(conn.settings)
                out.anydata(msg)
                conn.send_request(0x1B, 1, out.get(), f"MSGDELIVER to={target_pid}")
            else:
                out = nex_streams.StreamOut(target.settings)
                out.anydata(msg)
                target.send_request(0x1B, 1, out.get(), f"MSGDELIVER from={conn.pid} to={target_pid}")
            delivered.append(target_pid)
        except Exception as e:
            emit(f"{now()} MSG   deliver to pid={target_pid} failed: {e}")
    return delivered


def _message_delivery(self, req):
    """MessageDelivery (0x1B) DeliverMessage (method 1, no response): client->server chat/quick message."""
    s, method, body = self.settings, req["method"], req["body"]
    if method != 1:
        record_unhandled(0x1B, method)
        return
    try:
        st = nex_streams.StreamIn(body, s)
        msg = st.anydata()
    except Exception as e:
        emit(f"{now()} MSG   MessageDelivery parse failed: {e} body={body.hex()[:200]}")
        return
    # P4AU sends this request with a normal RMC call id and only releases its chat send queue after the
    # empty result: without the result a player can send one message per room join and then nothing more.
    _relay_user_message(self, msg, label="deliver")
    self.send_result(req)


def _messaging(self, req):
    """Messaging (0x17): P4AU uses DeliverMessage (1) to send room text/quick messages."""
    s, method, body = self.settings, req["method"], req["body"]
    st = nex_streams.StreamIn(body, s)
    out = nex_streams.StreamOut(s)
    proto = req["protocol"]
    if method == 1:  # DeliverMessage(anydata message) -> modified_message, sandbox ids, participants
        msg = st.anydata()
        _prepare_user_message(self, msg)
        targets = _message_targets(self, msg)
        out.anydata(msg)
        out.list([], out.u32)
        out.list(targets, out.pid)
        self.send_result(req, out.get())
        _relay_user_message(self, msg, label="messaging")
        return
    if method == 2:  # GetNumberOfMessages -> number
        out.u32(0)
    elif method == 3:  # GetMessageHeaders -> list<UserMessage>
        out.list([], out.add)
    elif method == 4:  # RetrieveAllMessagesWithinRange -> list<anydata>
        out.list([], out.anydata)
    elif method == 5:  # RetrieveMessages -> list<anydata>
        out.list([], out.anydata)
    elif method == 6:  # DeleteMessages
        pass
    elif method == 7:  # DeleteAllMessages -> number_deleted
        out.u32(0)
    else:
        record_unhandled(proto, method)
        self.send_nex(rmc_error_response(proto, method, req["call_id"], 0x80010002))
        return
    emit(f"{now()} MSG   messaging method={method} body={len(body)}B")
    self.send_result(req, out.get())


def _matchmaking(self, req):
    s, method, body = self.settings, req["method"], req["body"]
    st = nex_streams.StreamIn(body, s)
    out = nex_streams.StreamOut(s)
    ok = True
    if method == 16:  # GetParticipantsURLs(gid) -> list<StationURL>
        gid = st.u32()
        with LOCK:
            parts = list(MATCH_PARTICIPANTS.get(gid, []))
        urls = []
        for pid in parts:
            conn = CONNECTIONS.get(pid)
            if conn and conn.public_ip and conn.public_port:
                urls.append(make_participant_url(conn, pid))
        emit(f"{now()} MM    get_participants_urls gid={gid} parts={parts} -> {[str(u) for u in urls]}")
        out.list(urls, out.stationurl)
    elif method == 13:  # GetParticipants(gid) -> list<pid>
        gid = st.u32()
        with LOCK:
            parts = list(MATCH_PARTICIPANTS.get(gid, []))
        emit(f"{now()} MM    get_participants gid={gid} -> {parts}")
        out.list(parts, out.pid)
    elif method in (28, 41):  # GetSessionUrl / GetSessionUrls
        gid = st.u32()
        with LOCK:
            sess = MATCH_SESSIONS.get(gid)
            parts = list(MATCH_PARTICIPANTS.get(gid, []))
        urls = []
        if sess and parts:
            conn = CONNECTIONS.get(sess.host)
            if conn and conn.public_ip and conn.public_port:
                urls.append(make_participant_url(conn, sess.host))
        emit(f"{now()} MM    session_url(s) gid={gid} method={method} -> {[str(u) for u in urls]}")
        if method == 28:
            out.bool(bool(urls))
            out.string(str(urls[0]) if urls else "")
        else:
            out.list(urls, out.stationurl)
    elif method == 29:  # GetState(gid) -> bool, state
        gid = st.u32()
        with LOCK:
            sess = MATCH_SESSIONS.get(gid)
        out.bool(sess is not None)
        out.u32(int(getattr(sess, "state", 0) or 0) if sess is not None else 0)
    elif method in (30, 42, 6, 7, 8, 27, 38, 39, 40, 44):  # SetState / UpdateSessionHost / misc updates
        emit(f"{now()} MM    method={method} body={body.hex()[:200]}")
        if method in (42, 40, 44):  # UpdateSessionHost / ownership with a gid first
            try:
                gid = st.u32()
                with LOCK:
                    sess = MATCH_SESSIONS.get(gid)
                    if sess is not None and self.pid:
                        sess.host = self.pid
                        sess.owner = self.pid
                emit(f"{now()} MM    host/ownership updated gid={gid} pid={self.pid}")
            except Exception as e:
                emit(f"{now()} MM    host update parse error: {e}")
    elif method == 2:  # UnregisterGathering(gid) -> bool
        gid = st.u32()
        with LOCK:
            sess = MATCH_SESSIONS.pop(gid, None)
            parts = list(MATCH_PARTICIPANTS.pop(gid, []))
        owner = int(getattr(sess, "owner", 0) or 0) if sess is not None else 0
        if not owner:
            owner = self.pid or 0
        if self.pid and self.pid not in parts:
            parts.append(self.pid)
        ranked = sess is not None and bool(getattr(sess, "ranked", False))
        emit(f"{now()} MM    unregister_gathering gid={gid} ranked={ranked}")
        out.bool(True)
        self.send_result(req, out.get())
        # NEX Notification 109000 (Gathering unregistered) is sent to every participant, including
        # the owner: the game's room screen waits for it before leaving the room (without it the
        # "dissolve room" confirmation closes but the UI stays stuck on the room). Ranked sessions
        # are cleaned up after the result screen: sending 109000 there makes P4AU report "error while
        # searching a room" on the next search, so ranked unregister is silent.
        if ranked:
            return
        for target_pid in parts:
            conn = CONNECTIONS.get(target_pid) or (self if target_pid == self.pid else None)
            if conn is not None:
                try:
                    conn.send_notification(109000, owner, gid, 0, "", 0)
                except Exception as e:
                    emit(f"{now()} MM    unregister notification to pid={target_pid} failed: {e}")
        return
    elif method == 3:  # UnregisterGatherings(list<gid>) -> bool
        gids = st.list(st.u32)
        targets = []
        with LOCK:
            for gid in gids:
                sess = MATCH_SESSIONS.pop(gid, None)
                parts = list(MATCH_PARTICIPANTS.pop(gid, []))
                owner = int(getattr(sess, "owner", 0) or 0) if sess is not None else 0
                if not owner:
                    owner = self.pid or 0
                if self.pid and self.pid not in parts:
                    parts.append(self.pid)
                ranked = sess is not None and bool(getattr(sess, "ranked", False))
                targets.append((gid, owner, parts, ranked))
        emit(f"{now()} MM    unregister_gatherings gids={gids} ranked={[g for g, _, _, r in targets if r]}")
        out.bool(True)
        self.send_result(req, out.get())
        for gid, owner, parts, ranked in targets:
            if ranked:
                continue
            for target_pid in parts:
                conn = CONNECTIONS.get(target_pid) or (self if target_pid == self.pid else None)
                if conn is not None:
                    try:
                        conn.send_notification(109000, owner, gid, 0, "", 0)
                    except Exception as e:
                        emit(f"{now()} MM    unregister notification gid={gid} to pid={target_pid} failed: {e}")
        return
    elif method == 12:  # CancelParticipation(gid, message)
        gid = st.u32()
        msg = st.string()
        pid = self.pid
        info = _remove_room_participant(gid, pid)
        emit(f"{now()} MM    cancel_participation gid={gid} pid={pid} msg={msg!r} remaining={info['remaining']}")
    elif method in (17, 18, 19, 20, 21, 22, 23, 24, 25, 26):  # FindBy* queries
        # Best-effort: consume the request and return matching rooms or an empty list.
        if method in (20, 21):
            gid = st.u32()
            with LOCK:
                sess = MATCH_SESSIONS.get(gid)
                found = [sess] if sess is not None else []
            out.list(found, out.add)
        elif method == 22:  # FindByOwner(pid)
            owner = st.pid()
            with LOCK:
                found = [s for s in MATCH_SESSIONS.values() if int(getattr(s, "owner", 0) or 0) == int(owner)]
            out.list(found, out.add)
        elif method == 23:  # FindByParticipants(list<pid>)
            pids = set(st.list(st.pid))
            with LOCK:
                found = [s for gid, s in MATCH_SESSIONS.items()
                         if pids.intersection(MATCH_PARTICIPANTS.get(gid, []))]
            out.list(found, out.add)
        else:
            out.list([], out.add)
        emit(f"{now()} MM    find method={method}")
    else:
        record_unhandled(0x15, method)
        emit(f"{now()} MM    unhandled protocol 0x15 method={method} body={body.hex()[:400]}")
        ok = False
    if not ok:
        self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
        return
    self.send_result(req, out.get())
    if method == 12:
        _notify_room_leave(self, info, kind=NOTIF_PARTICIPATION_CANCELLED, message=msg)


def _matchmaking_ext(self, req):
    s, method, body = self.settings, req["method"], req["body"]
    st = nex_streams.StreamIn(body, s)
    out = nex_streams.StreamOut(s)
    ok = True
    if method == 1:  # EndParticipation(gid, message) -> bool
        gid = st.u32()
        msg = st.string()
        pid = self.pid
        info = _remove_room_participant(gid, pid)
        emit(f"{now()} MMEXT end_participation gid={gid} pid={pid} msg={msg!r} "
             f"remaining={info['remaining']} dissolved={info['dissolved']} owner={info['owner']}")
        out.bool(True)
        self.send_result(req, out.get())
        _notify_room_leave(self, info, kind=NOTIF_PARTICIPATION_ENDED, message=msg)
        return
    elif method == 2:  # EndParticipation? no: protocol 0x32 method 2 is GetParticipants in this variant
        gid = st.u32()
        only_active = st.bool()
        with LOCK:
            parts = list(MATCH_PARTICIPANTS.get(gid, []))
        emit(f"{now()} MMEXT get_participants gid={gid} only_active={only_active} -> {parts}")
        out.list(parts, out.pid)
    elif method == 4:  # GetParticipantsURLs(list<gid>) -> list<GatheringURLs>
        gids = st.list(st.u32)
        entries = []
        for gid in gids:
            gu = nex_matchmaking.GatheringURLs()
            gu.gid = gid
            urls = []
            with LOCK:
                parts = list(MATCH_PARTICIPANTS.get(gid, []))
            for pid in parts:
                conn = CONNECTIONS.get(pid)
                if conn and conn.public_ip and conn.public_port:
                    urls.append(make_participant_url(conn, pid))
            gu.urls = urls
            entries.append(gu)
        emit(f"{now()} MMEXT get_participants_urls gids={gids}")
        out.list(entries, out.add)
    elif method == 5:  # GetGatheringRelations(id, descr) -> string
        gid = st.u32()
        descr = st.string()
        emit(f"{now()} MMEXT get_gathering_relations gid={gid} descr={descr!r}")
        out.string("")
    else:
        record_unhandled(0x32, method)
        emit(f"{now()} MMEXT unhandled protocol 0x32 method={method} body={body.hex()[:400]}")
        ok = False
    if not ok:
        self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
        return
    self.send_result(req, out.get())


def _make_referee_stats(row):
    stats = nex_matchmaking.MatchmakeRefereeStats()
    for field in ("unique_id", "category", "pid", "recent_disconnection", "recent_violation",
                  "recent_mismatch", "recent_win", "recent_loss", "recent_draw",
                  "total_disconnect", "total_violation", "total_mismatch", "total_win",
                  "total_loss", "total_draw", "rating_value"):
        val = row.get(field, 0)
        if field == "pid":
            setattr(stats, field, int(val or 0))
        else:
            setattr(stats, field, int(val or 0))
    return stats


def _make_referee_round(r):
    rnd = nex_matchmaking.MatchmakeRefereeRound()
    rnd.id = int(r.get("id", 0))
    rnd.gid = int(r.get("gid", 0))
    rnd.state = int(r.get("state", 0))
    rnd.personal_data_category = int(r.get("category", 0))
    results = []
    for item in r.get("results") or []:
        obj = nex_matchmaking.MatchmakeRefereePersonalRoundResult()
        obj.pid = int(item.get("pid", 0) or 0)
        obj.personal_round_result_flag = int(item.get("personal_round_result_flag", 0) or 0)
        obj.round_win_loss = int(item.get("round_win_loss", 0) or 0)
        obj.rating_change = int(item.get("rating_change", 0) or 0)
        try:
            obj.buffer = bytes.fromhex(item.get("buffer", "") or "")
        except Exception:
            obj.buffer = b""
        results.append(obj)
    rnd.results = results
    return rnd


def _referee(self, req):
    s, method, body = self.settings, req["method"], req["body"]
    st = nex_streams.StreamIn(body, s)
    out = nex_streams.StreamOut(s)
    store = ensure_store()
    pid = self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID)
    try:
        if method == 1:  # StartRound(MatchmakeRefereeStartRoundParam) -> round_id
            param = st.extract(nex_matchmaking.MatchmakeRefereeStartRoundParam)
            round_id = store.referee_start_round(param.gid, param.personal_data_category, param.pids, pid)
            record_stat("referee_rounds_started")
            emit(f"{now()} REF   start_round id={round_id} gid={param.gid} pid={pid} "
                 f"category={param.personal_data_category} pids={param.pids}")
            out.u64(round_id)
        elif method == 2:  # GetStartRoundParam(round_id)
            round_id = st.u64()
            rnd = store.referee_get_round(round_id)
            if not rnd:
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010001))
                return
            param = nex_matchmaking.MatchmakeRefereeStartRoundParam()
            param.personal_data_category = int(rnd.get("category", 0))
            param.gid = int(rnd.get("gid", 0))
            param.pids = list(rnd.get("pids") or [])
            emit(f"{now()} REF   get_start_round_param id={round_id}")
            out.add(param)
        elif method == 3:  # EndRound(MatchmakeRefereeEndRoundParam)
            param = st.extract(nex_matchmaking.MatchmakeRefereeEndRoundParam)
            ok = store.referee_end_round(param.round_id, param.results, True)
            if not ok:
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010001))
                return
            record_stat("referee_rounds_ended")
            emit(f"{now()} REF   end_round id={param.round_id} pid={pid} results={len(param.results)}")
        elif method == 4:  # EndRoundWithoutReport(round_id)
            round_id = st.u64()
            store.referee_end_round(round_id, [], True)
            emit(f"{now()} REF   end_round_without_report id={round_id} pid={pid}")
        elif method == 5:  # GetRoundParticipants(round_id) -> list<pid>
            round_id = st.u64()
            pids = store.referee_round_participants(round_id)
            emit(f"{now()} REF   get_round_participants id={round_id} -> {pids}")
            out.list(pids, out.pid)
        elif method == 6:  # GetNotSummarizedRound() -> list<MatchmakeRefereeRound>
            rounds = store.referee_not_summarized(pid)
            emit(f"{now()} REF   get_not_summarized_round pid={pid} -> {len(rounds)}")
            out.list([_make_referee_round(r) for r in rounds], out.add)
        elif method == 7:  # GetRound(round_id)
            round_id = st.u64()
            rnd = store.referee_get_round(round_id)
            if not rnd:
                self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010001))
                return
            emit(f"{now()} REF   get_round id={round_id}")
            out.add(_make_referee_round(rnd))
        elif method == 8:  # GetStatsPrimary(MatchmakeRefereeStatsTarget)
            target = st.extract(nex_matchmaking.MatchmakeRefereeStatsTarget)
            row = store.referee_get_stats(target.pid, target.category)
            emit(f"{now()} REF   get_stats_primary pid={target.pid} cat={target.category}")
            out.add(_make_referee_stats(row))
        elif method == 9:  # GetStatsPrimaries(list<target>)
            targets = st.list(nex_matchmaking.MatchmakeRefereeStatsTarget)
            stats = []
            results = []
            for target in targets:
                stats.append(_make_referee_stats(store.referee_get_stats(target.pid, target.category)))
                results.append(nex_common.Result.success())
            emit(f"{now()} REF   get_stats_primaries n={len(targets)}")
            out.list(stats, out.add)
            out.list(results, out.result)
        elif method == 10:  # GetStatsAll(target)
            target = st.extract(nex_matchmaking.MatchmakeRefereeStatsTarget)
            rows = store.referee_get_stats_all(target.pid)
            emit(f"{now()} REF   get_stats_all pid={target.pid} -> {len(rows)}")
            out.list([_make_referee_stats(r) for r in rows], out.add)
        elif method in (11, 12):  # CreateStats / GetOrCreateStats(MatchmakeRefereeStatsInitParam)
            param = st.extract(nex_matchmaking.MatchmakeRefereeStatsInitParam)
            row = store.referee_get_stats(pid, param.category, param.initial_rating)
            emit(f"{now()} REF   method={method} pid={pid} cat={param.category} "
                 f"rating={param.initial_rating}")
            out.add(_make_referee_stats(row))
        elif method == 13:  # ResetStats
            store.referee_reset_stats(pid)
            emit(f"{now()} REF   reset_stats pid={pid}")
        else:
            emit(f"{now()} REF   unhandled method={method} body={body.hex()}")
            self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
            return
    except Exception as e:
        import traceback
        emit(f"{now()} REF   error method={method}: {e}")
        emit(traceback.format_exc())
        self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
        return
    self.send_result(req, out.get())


def _friend_dt(timestamp):
    try:
        ts = float(timestamp or 0)
    except Exception:
        ts = 0.0
    if ts <= 0:
        return nex_common.DateTime.never()
    # NEX DateTime is a packed calendar value, not the Y2038 Unix epoch; clamp bogus values to now.
    if ts > 253402300799:
        ts = time.time()
    return nex_common.DateTime.fromtimestamp(ts)


def _friend_name(pid, profile=None):
    acct = ensure_store().get_account(int(pid))
    if acct:
        name = acct.get("nickname") or acct.get("username")
        if name:
            return str(name)[:31]
    if profile:
        nna = profile.get("nna_info")
        pi = getattr(nna, "principal_info", None) if nna is not None else None
        if pi is not None:
            name = getattr(pi, "nnid", None) or getattr(getattr(pi, "mii", None), "name", None)
            if name:
                return str(name)[:31]
    return str(pid)[:31]


def _friend_profile(pid):
    with LOCK:
        return dict(FRIEND_PROFILES.get(int(pid)) or {})


def _friend_principal_info(pid, profile=None):
    info = nex_friends.PrincipalBasicInfo()
    info.pid = int(pid)
    name = _friend_name(pid, profile)
    info.nnid = name
    mii = nex_friends.MiiV2()
    mii.name = name
    mii.unk1 = 0
    mii.unk2 = 0
    mii.data = b""
    mii.datetime = nex_common.DateTime.now()
    if profile:
        nna = profile.get("nna_info")
        pi = getattr(nna, "principal_info", None) if nna is not None else None
        src_mii = getattr(pi, "mii", None) if pi is not None else profile.get("mii")
        if src_mii is not None:
            try:
                mii.unk1 = int(getattr(src_mii, "unk1", 0) or 0) & 0xFF
                mii.unk2 = int(getattr(src_mii, "unk2", 0) or 0) & 0xFF
                raw = getattr(src_mii, "data", b"") or b""
                if isinstance(raw, (bytes, bytearray)):
                    mii.data = bytes(raw)
                dt = getattr(src_mii, "datetime", None)
                if isinstance(dt, nex_common.DateTime):
                    mii.datetime = dt
            except Exception:
                pass
    info.mii = mii
    info.unk = 2
    return info


def _friend_comment(profile=None):
    comment = nex_friends.Comment()
    comment.unk = 0
    comment.text = ""
    comment.changed = nex_common.DateTime.now()
    src = profile.get("comment") if profile else None
    if src is not None:
        try:
            comment.unk = int(getattr(src, "unk", 0) or 0) & 0xFF
            comment.text = str(getattr(src, "text", "") or "")
            dt = getattr(src, "changed", None)
            if isinstance(dt, nex_common.DateTime):
                comment.changed = dt
        except Exception:
            pass
    return comment


def _friend_preference(profile=None):
    pref = nex_friends.PrincipalPreference()
    pref.show_online_status = True
    pref.show_current_title = True
    pref.block_friend_requests = False
    src = profile.get("preference") if profile else None
    if src is not None:
        try:
            pref.show_online_status = bool(getattr(src, "show_online_status", True))
            pref.show_current_title = bool(getattr(src, "show_current_title", True))
            pref.block_friend_requests = bool(getattr(src, "block_friend_requests", False))
        except Exception:
            pass
    return pref


def _friend_presence(pid, profile=None):
    pres = nex_friends.NintendoPresenceV2()
    online = int(pid) in CONNECTIONS
    pres.is_online = online
    pres.pid = int(pid) & 0xFFFFFFFF  # field is u32 in NintendoPresenceV2
    src = profile.get("presence") if profile else None
    if online and src is not None:
        try:
            for field in ("flags", "unk1", "message", "unk2", "unk3", "game_server_id", "unk4",
                          "gathering_id", "application_data", "unk5", "unk6", "unk7"):
                setattr(pres, field, getattr(src, field, getattr(pres, field)))
            gk = getattr(src, "game_key", None)
            if gk is not None:
                pres.game_key.title_id = int(getattr(gk, "title_id", 0) or 0)
                pres.game_key.title_version = int(getattr(gk, "title_version", 0) or 0)
        except Exception:
            pass
    return pres


def _friend_info(pid, befriended_ts, profile=None):
    store = ensure_store()
    acct = store.get_account(int(pid))
    info = nex_friends.FriendInfo()
    nna = nex_friends.NNAInfo()
    nna.principal_info = _friend_principal_info(pid, profile)
    nna.unk1 = 94
    nna.unk2 = 11
    info.nna_info = nna
    info.presence = _friend_presence(pid, profile)
    info.comment = _friend_comment(profile)
    info.befriended = _friend_dt(befriended_ts)
    if int(pid) in CONNECTIONS:
        info.last_online = nex_common.DateTime.now()
    else:
        info.last_online = _friend_dt((acct or {}).get("last_seen") or befriended_ts)
    info.unk = 0
    return info


def _friend_request_id(requester, recipient):
    digest = hashlib.sha256(f"friend-request:{int(requester)}:{int(recipient)}".encode("utf-8")).digest()
    value = int.from_bytes(digest[:8], "little")
    return value or 1


def _friend_request(requester, recipient, created_at, message_text="", display_pid=None):
    req = nex_friends.FriendRequest()
    shown = requester if display_pid is None else display_pid
    req.principal_info = _friend_principal_info(shown, _friend_profile(shown))
    msg = nex_friends.FriendRequestMessage()
    msg.friend_request_id = _friend_request_id(requester, recipient)
    msg.unk1 = 0
    msg.unk2 = 0
    msg.message = str(message_text or "")
    msg.unk3 = 0
    msg.string = ""
    msg.game_key = nex_friends.GameKey()
    msg.datetime = _friend_dt(created_at)
    msg.expires = nex_common.DateTime.future()
    req.message = msg
    req.sent = _friend_dt(created_at)
    return req


def _find_friend_request(pid, request_id):
    """Return (direction, other_pid, created_at) for a request id visible to pid."""
    store = ensure_store()
    incoming, outgoing = store.list_friend_requests(pid)
    for item in incoming:
        other = int(item["pid"])
        if _friend_request_id(other, pid) == int(request_id):
            return "incoming", other, item.get("created_at") or time.time()
    for item in outgoing:
        other = int(item["pid"])
        if _friend_request_id(pid, other) == int(request_id):
            return "outgoing", other, item.get("created_at") or time.time()
    return None, None, None


def _blacklisted_principal(pid, since):
    item = nex_friends.BlacklistedPrincipal()
    item.principal_info = _friend_principal_info(pid, _friend_profile(pid))
    item.game_key = nex_friends.GameKey()
    item.since = _friend_dt(since)
    return item


def _update_friend_profile(pid, nna_info=None, presence=None, birthday=None, comment=None, preference=None, mii=None):
    with LOCK:
        profile = FRIEND_PROFILES.setdefault(int(pid), {})
        if nna_info is not None:
            profile["nna_info"] = nna_info
        if presence is not None:
            profile["presence"] = presence
        if birthday is not None:
            profile["birthday"] = birthday
        if comment is not None:
            profile["comment"] = comment
        if preference is not None:
            profile["preference"] = preference
        if mii is not None:
            profile["mii"] = mii
            nna = profile.get("nna_info")
            pi = getattr(nna, "principal_info", None) if nna is not None else None
            if pi is not None:
                pi.mii = mii
        profile["updated"] = time.time()
        return dict(profile)


def _friends(self, req):
    """Friends V2 wired to the persistent SQLite friend graph plus the small HTTP/launcher graph."""
    s, method, body = self.settings, req["method"], req["body"]
    st = nex_streams.StreamIn(body, s)
    out = nex_streams.StreamOut(s)
    proto = req["protocol"]
    emit(f"{now()} FRI   protocol={proto} method={method} body={len(body)}B")
    if nex_friends is None:
        record_unhandled(proto, method)
        self.send_nex(rmc_error_response(proto, method, req["call_id"], 0x80010002))
        return
    pid = int(self.pid or (SESSIONS[TARGET_PID][1] if TARGET_PID in SESSIONS else TARGET_PID))
    store = ensure_store()
    try:
        if proto == 0x65:
            # Legacy Friends V1 is not used by P4AU's RED client; keep its updates no-op.
            if method in (1, 2, 3, 4, 5, 11, 12, 13, 14, 15, 16, 18, 19, 20, 21, 22, 23, 24, 25, 26):
                pass
            else:
                record_unhandled(proto, method)
                self.send_nex(rmc_error_response(proto, method, req["call_id"], 0x80010002))
                return
        elif method == 1:
            # UpdateAndGetAllInformation(NNAInfo, NintendoPresenceV2, birthday) ->
            # PrincipalPreference, Comment, friends[], sent[], received[], blacklist[], bool,
            # persistent_notifications[], bool.
            nna_info = presence = birthday = None
            try:
                nna_info = st.extract(nex_friends.NNAInfo)
                presence = st.extract(nex_friends.NintendoPresenceV2)
                birthday = st.datetime()
            except Exception as e:
                emit(f"{now()} FRI   update_and_get_all_information parse warning: {e}")
            profile = _update_friend_profile(pid, nna_info=nna_info, presence=presence, birthday=birthday)
            pref = _friend_preference(profile)
            comment = _friend_comment(profile)
            friends = [_friend_info(int(row["pid"]), row.get("created_at") or time.time(),
                                    _friend_profile(int(row["pid"])))
                       for row in store.list_friends(pid)]
            incoming, outgoing = store.list_friend_requests(pid)
            sent = [_friend_request(pid, int(row["pid"]), row.get("created_at") or time.time(),
                                    display_pid=int(row["pid"]))
                    for row in outgoing]
            received = [_friend_request(int(row["pid"]), pid, row.get("created_at") or time.time())
                        for row in incoming]
            with LOCK:
                blacklist = [_blacklisted_principal(other, since)
                             for other, since in (FRIEND_BLACKLIST.get(pid) or {}).items()]
            out.add(pref)
            out.add(comment)
            out.list(friends, out.add)
            out.list(sent, out.add)
            out.list(received, out.add)
            out.list(blacklist, out.add)
            out.bool(False)
            out.list([], out.add)   # persistent notifications
            out.bool(False)
            emit(f"{now()} FRI   all_info pid={pid} friends={len(friends)} sent={len(sent)} "
                 f"received={len(received)} blacklist={len(blacklist)}")
        elif method in (2, 3):
            # AddFriend(pid) / AddFriendByName(name) -> FriendRequest, FriendInfo.
            if method == 2:
                target = int(st.pid())
                label = str(target)
            else:
                name = st.string().strip()
                acct = store.get_account_by_username(name) if name else None
                if not acct and name.isdigit():
                    acct = store.get_account(int(name))
                if not acct and name:
                    rows = store._all("SELECT * FROM accounts WHERE nickname=? COLLATE NOCASE", (name,))
                    acct = dict(rows[0]) if rows else None
                if not acct:
                    raise LookupError(f"cuenta no encontrada: {name!r}")
                target = int(acct["pid"])
                label = name
            if target == pid:
                raise ValueError("no puedes añadirte a ti mismo")
            if store.get_account(target) is None:
                raise LookupError(f"cuenta no encontrada: {target}")
            status = store.add_friend_request(pid, target)
            now_ts = time.time()
            req_obj = _friend_request(pid, target, now_ts, display_pid=target)
            info_obj = _friend_info(target, now_ts, _friend_profile(target))
            out.add(req_obj)
            out.add(info_obj)
            emit(f"{now()} FRI   add_friend pid={pid} target={label} status={status}")
        elif method == 4:  # RemoveFriend(pid)
            target = int(st.pid())
            store.remove_friend(pid, target)
            emit(f"{now()} FRI   remove_friend pid={pid} target={target}")
        elif method == 5:
            # AddFriendRequest(unk1, unk2, unk3, unk4, unk5, game_key, unk6): not used by P4AU (it calls
            # AddFriend(pid)); accept and create a request when unk1 is a real PID, otherwise return empty objects.
            unk1 = st.u32()
            st.u8()
            msg_text = st.string()
            st.u8()
            st.string()
            st.extract(nex_friends.GameKey)
            st.datetime()
            target = int(unk1)
            if target and target != pid and store.get_account(target) is not None:
                store.add_friend_request(pid, target)
                out.add(_friend_request(pid, target, time.time(), msg_text, display_pid=target))
                out.add(_friend_info(target, time.time(), _friend_profile(target)))
                emit(f"{now()} FRI   add_friend_request pid={pid} target={target}")
            else:
                out.add(_friend_request(pid, pid, time.time(), msg_text))
                out.add(_friend_info(pid, time.time(), _friend_profile(pid)))
                emit(f"{now()} FRI   add_friend_request ignored unk1={unk1}")
        elif method == 6:  # CancelFriendRequest(id)
            request_id = st.u64()
            direction, other, _ = _find_friend_request(pid, request_id)
            if other is not None and direction == "outgoing":
                store.remove_friend(pid, other)
            emit(f"{now()} FRI   cancel_friend_request pid={pid} id={request_id} other={other}")
        elif method == 7:  # AcceptFriendRequest(id) -> FriendInfo
            request_id = st.u64()
            direction, other, created = _find_friend_request(pid, request_id)
            if other is None or direction != "incoming":
                raise LookupError(f"solicitud no encontrada: {request_id}")
            store.accept_friend_request(pid, other)
            out.add(_friend_info(other, created, _friend_profile(other)))
            emit(f"{now()} FRI   accept_friend_request pid={pid} other={other}")
        elif method == 8:  # DeleteFriendRequest(id) (receiver deletes without blocking)
            request_id = st.u64()
            direction, other, _ = _find_friend_request(pid, request_id)
            if other is not None:
                store.remove_friend(pid, other)
            emit(f"{now()} FRI   delete_friend_request pid={pid} id={request_id} other={other}")
        elif method == 9:  # DenyFriendRequest(id) -> BlacklistedPrincipal
            request_id = st.u64()
            direction, other, _ = _find_friend_request(pid, request_id)
            if other is None or direction != "incoming":
                raise LookupError(f"solicitud no encontrada: {request_id}")
            store.remove_friend(pid, other)
            now_ts = time.time()
            with LOCK:
                FRIEND_BLACKLIST.setdefault(pid, {})[int(other)] = now_ts
            out.add(_blacklisted_principal(other, now_ts))
            emit(f"{now()} FRI   deny_friend_request pid={pid} other={other}")
        elif method == 10:  # MarkFriendRequestsAsReceived(list<u64>)
            ids = st.list(st.u64)
            emit(f"{now()} FRI   mark_received pid={pid} n={len(ids)}")
        elif method == 11:  # AddBlackList(BlacklistedPrincipal) -> BlacklistedPrincipal
            principal = st.extract(nex_friends.BlacklistedPrincipal)
            other = int(principal.principal_info.pid)
            now_ts = time.time()
            with LOCK:
                FRIEND_BLACKLIST.setdefault(pid, {})[other] = now_ts
            out.add(_blacklisted_principal(other, now_ts))
            emit(f"{now()} FRI   add_blacklist pid={pid} other={other}")
        elif method == 12:  # RemoveBlackList(pid)
            other = int(st.pid())
            with LOCK:
                (FRIEND_BLACKLIST.get(pid) or {}).pop(other, None)
            emit(f"{now()} FRI   remove_blacklist pid={pid} other={other}")
        elif method == 13:  # UpdatePresence(NintendoPresenceV2)
            presence = st.extract(nex_friends.NintendoPresenceV2)
            _update_friend_profile(pid, presence=presence)
            emit(f"{now()} FRI   update_presence pid={pid}")
        elif method == 14:  # UpdateMii(MiiV2) -> DateTime
            mii = st.extract(nex_friends.MiiV2)
            now_dt = nex_common.DateTime.now()
            mii.datetime = now_dt
            _update_friend_profile(pid, mii=mii)
            out.datetime(now_dt)
            emit(f"{now()} FRI   update_mii pid={pid}")
        elif method == 15:  # UpdateComment(Comment) -> DateTime
            comment = st.extract(nex_friends.Comment)
            now_dt = nex_common.DateTime.now()
            comment.changed = now_dt
            _update_friend_profile(pid, comment=comment)
            out.datetime(now_dt)
            emit(f"{now()} FRI   update_comment pid={pid} text={comment.text!r}")
        elif method == 16:  # UpdatePreference(PrincipalPreference)
            pref = st.extract(nex_friends.PrincipalPreference)
            _update_friend_profile(pid, preference=pref)
            emit(f"{now()} FRI   update_preference pid={pid} online={pref.show_online_status} "
                 f"title={pref.show_current_title} block={pref.block_friend_requests}")
        elif method == 17:  # GetBasicInfo(list<pid>) -> list<PrincipalBasicInfo>
            pids = [int(p) for p in st.list(st.pid)]
            infos = [_friend_principal_info(p, _friend_profile(p)) for p in pids]
            out.list(infos, out.add)
            emit(f"{now()} FRI   get_basic_info pid={pid} pids={pids}")
        elif method == 18:  # DeletePersistentNotification(list<PersistentNotification>)
            notifications = st.list(lambda: st.extract(nex_friends.PersistentNotification))
            emit(f"{now()} FRI   delete_notifications pid={pid} n={len(notifications)}")
        elif method == 19:  # CheckSettingStatus() -> u8
            out.u8(0)
            emit(f"{now()} FRI   check_setting_status pid={pid}")
        elif method == 20:  # GetRequestBlockSettings(list<u32>) -> list<PrincipalRequestBlockSetting>
            pids = st.list(st.u32)
            settings_list = []
            for p in pids:
                item = nex_friends.PrincipalRequestBlockSetting()
                item.pid = int(p)
                item.blocked = False
                settings_list.append(item)
            out.list(settings_list, out.add)
            emit(f"{now()} FRI   get_request_block_settings pid={pid} n={len(settings_list)}")
        else:
            record_unhandled(proto, method)
            self.send_nex(rmc_error_response(proto, method, req["call_id"], 0x80010002))
            return
    except Exception as e:
        import traceback
        emit(f"{now()} FRI   error method={method}: {e}")
        emit(traceback.format_exc())
        self.send_nex(rmc_error_response(proto, method, req["call_id"], 0x80010002))
        return
    self.send_result(req, out.get())


def _nat_endpoint_override(pid):
    """Manual external endpoint for a PID (config nat_endpoints: {"<pid>": "ip:port"}), or None."""
    table = SERVER_CONFIG.get("nat_endpoints") or {}
    if not isinstance(table, dict) or pid is None:
        return None
    value = table.get(str(pid))
    if not value:
        return None
    try:
        host, port = str(value).rsplit(":", 1)
        return host.strip(), int(port)
    except Exception:
        return None


def _consume_nat_endpoint(peer_ip):
    """Pick the NNCS probe endpoint for a client reporting ReportNatProperties.

    Normally the NNCS probe source IP equals the secure WebSocket peer IP. A PC on the server machine itself
    may resolve NNCS to 127.0.0.1 while its secure connection uses the advertised LAN IP; in that case consume
    the newest loopback probe and rewrite its address to the LAN peer IP so other players receive a reachable
    StationURL (the game's UDP socket port is the same, only the source address differs).
    """
    now_m = time.monotonic()
    chosen = None
    with NAT_OUT_LOCK:
        # Consume probe bursts in FIFO order (oldest first), not newest: two devices behind the same NAT (or
        # two local test clients) send their NNCS bursts back-to-back and then ReportNatProperties in the
        # same order. Taking the newest gave the first reporter the second device's port and left the other
        # with no endpoint, breaking NAT traversal between phone and PC on the same network.
        NAT_PENDING_ENDPOINTS[:] = [e for e in NAT_PENDING_ENDPOINTS if now_m - e[0] < 5.0]
        for i, (t, ip, port) in enumerate(NAT_PENDING_ENDPOINTS):
            if ip == peer_ip:
                chosen = (i, ip, port)
                break
        if chosen is None:
            for i, (t, ip, port) in enumerate(NAT_PENDING_ENDPOINTS):
                if ip.startswith("127."):
                    chosen = (i, ip, port)
                    break
        if chosen is not None:
            i, orig_ip, orig_port = chosen
            # Remove the whole burst for that endpoint (the same probe arrives many times), leaving other
            # clients' pending endpoints intact for their own ReportNatProperties.
            NAT_PENDING_ENDPOINTS[:] = [e for e in NAT_PENDING_ENDPOINTS if not (e[1] == orig_ip and e[2] == orig_port)]
            out_ip = orig_ip
            if orig_ip.startswith("127.") and peer_ip and not peer_ip.startswith("127."):
                out_ip = peer_ip
            return out_ip, orig_port
    return None


def _nattraversal(self, req):
    s, method, body = self.settings, req["method"], req["body"]
    st = nex_streams.StreamIn(body, s)
    out = nex_streams.StreamOut(s)
    if method == 5:  # ReportNatProperties(natm, natf, rtt)
        try:
            natm, natf, rtt = st.u32(), st.u32(), st.u32()
            self.natm, self.natf = natm, natf
            override = _nat_endpoint_override(self.pid)
            if override:
                self.public_ip, self.public_port = override
            else:
                endpoint = _consume_nat_endpoint(self.peer_ip)
                if endpoint:
                    self.public_ip, self.public_port = endpoint
            emit(f"{now()} NAT   report properties natm={natm} natf={natf} rtt={rtt} "
                 f"endpoint={self.public_ip}:{self.public_port}")
        except Exception as e:
            emit(f"{now()} NAT   report properties parse error: {e} body={body.hex()}")
    elif method in (1, 3):  # RequestProbeInitiation / Ext
        targets = st.list(st.stationurl)
        station_to_probe = st.stationurl() if method == 3 else None
        override = _nat_endpoint_override(self.pid)
        if override and not (self.public_ip and self.public_port):
            self.public_ip, self.public_port = override
        if station_to_probe is None:
            ip = self.public_ip or self.peer_ip
            port = self.public_port or 0
            station_to_probe = nex_common.StationURL.parse(
                f"prudp:/address={ip};port={port};Pl=3;Tpt=2;natf={self.natf};natm={self.natm};pmp=0;"
                f"sid=30;upnp=0;type=2;PID={self.pid or 0};RVCID={self.connection_id}")
        # Fill in the private probe endpoint and allow the target to initiate its probe: the game expects
        # the server-forwarded station to carry Ntrpa/Ntrpp and probeinit=1 (its own request sometimes omits them).
        try:
            force_public = bool(SERVER_CONFIG.get("probe_station_public"))
            public_ip = self.public_ip or (override[0] if override else None)
            public_port = self.public_port or (override[1] if override else None)
            if force_public and public_ip and public_port:
                station_to_probe["address"] = public_ip
                station_to_probe["port"] = str(public_port)
                station_to_probe["Ntrpa"] = public_ip
                station_to_probe["Ntrpp"] = str(public_port)
            else:
                private_ip = self.peer_ip
                for u in getattr(self, "urls", []) or []:
                    su = str(u)
                    for part in su.split(":/", 1)[-1].split(";"):
                        if part.startswith("address="):
                            private_ip = part.split("=", 1)[1]
                            break
                port_str = station_to_probe["port"]
                try:
                    pport = int(port_str)
                except Exception:
                    pport = self.public_port or 0
                if not station_to_probe["Ntrpa"]:
                    station_to_probe["Ntrpa"] = private_ip
                if not station_to_probe["Ntrpp"]:
                    station_to_probe["Ntrpp"] = pport
            station_to_probe["probeinit"] = 1
        except Exception as e:
            emit(f"{now()} NAT   probe URL augment warning: {e}")
        emit(f"{now()} NAT   probe initiation method={method} targets={[str(u) for u in targets]} "
             f"probe={station_to_probe}")
        body_out = nex_streams.StreamOut(s)
        body_out.stationurl(station_to_probe)
        probe_body = body_out.get()
        for u in targets:
            if not isinstance(u, nex_common.StationURL):
                continue
            try:
                tpid = int(u["PID"])
            except Exception:
                tpid = 0
            if not tpid:
                try:
                    tport = int(u["port"])
                    for pid, conn in list(CONNECTIONS.items()):
                        if conn.public_port == tport:
                            tpid = pid
                            break
                except Exception:
                    pass
            if tpid and tpid != (self.pid or 0):
                conn = CONNECTIONS.get(tpid)
                now_m = time.monotonic()
                key = (self.pid, tpid)
                if now_m - NAT_INITIATE_LAST.get(key, 0.0) < 1.5:
                    continue  # already told this peer to probe back recently; ignore retry storms
                NAT_INITIATE_LAST[key] = now_m
                emit(f"{now()} NAT   -> InitiateProbe to pid={tpid} ({'found' if conn else 'missing'})")
                if conn:
                    conn.send_request(3, 2, probe_body, f"NAT InitiateProbe from pid={self.pid}")
    elif method == 2:  # InitiateProbe (client response / server request)
        emit(f"{now()} NAT   initiate probe body={body.hex()[:200]}")
    elif method in (4, 7):  # ReportNatTraversalResult / Detail
        try:
            if method == 4:
                cid = st.u32(); result = st.bool()
                emit(f"{now()} NAT   report result method=4 cid={cid} result={result} body={body.hex()}")
            else:
                cid = st.u32(); result = st.bool(); detail = st.s32(); rtt = st.u32()
                emit(f"{now()} NAT   report result method=7 cid={cid} result={result} detail={detail} rtt={rtt}")
        except Exception as e:
            emit(f"{now()} NAT   report result method={method} parse error: {e} body={body.hex()}")
    elif method == 6:  # GetRelaySignatureKey
        out.u32(0)
        out.datetime(nex_common.DateTime.now())
        out.string("")
        out.u16(0)
        out.u32(0)
        out.u32(0x23380901)
    else:
        emit(f"{now()} NAT   unhandled method={method} body={body.hex()}")
        self.send_nex(rmc_error_response(req["protocol"], method, req["call_id"], 0x80010002))
        return
    self.send_result(req, out.get())


PrudpSession._ranking2 = _ranking2
PrudpSession._datastore = _datastore
PrudpSession._matchmake_ext = _matchmake_ext
PrudpSession._matchmaking = _matchmaking
PrudpSession._matchmaking_ext = _matchmaking_ext
PrudpSession._referee = _referee
PrudpSession._friends = _friends
PrudpSession._nattraversal = _nattraversal
PrudpSession._messaging = _messaging
PrudpSession._message_delivery = _message_delivery


NAT_PENDING_ENDPOINTS = []  # (monotonic_time, ip, port) from NNCS probe bursts, consumed by ReportNatProperties
NAT_INITIATE_LAST = {}      # (from_pid, target_pid) -> monotonic time (throttle the InitiateProbe ping-pong)
NAT_OUT = []
NAT_OUT_LOCK = threading.Lock()
NAT_SEEN = {}  # (addr, mt) -> last monotonic time (collapse duplicate probes in a burst)
NAT_LAST_ENQUEUE = 0.0


def nat_flusher():
    """Send NNCS replies in batches so the game's NAT probe burst sees all reply types (101/102/103)."""
    global NAT_LAST_ENQUEUE
    while True:
        time.sleep(0.002)
        with NAT_OUT_LOCK:
            if not NAT_OUT or time.monotonic() - NAT_GLOBAL_LAST[0] < 0.02:
                continue
            batch = NAT_OUT[:]
            NAT_OUT.clear()
        # send without logging in between: the game reads until the first EAGAIN, so all reply types must be
        # in the socket queue before it wakes.
        sent = []
        # Send 101 (same IP/port) then 102 (same IP/other port) then 103 (other IP) so the game's first
        # recv drain always includes the port-filtering reply before the other-IP reply.
        batch.sort(key=lambda e: e[0])
        for _order, sock, resp, addr, desc in batch:
            try:
                sock.sendto(resp, addr)
                sent.append((addr, desc))
            except OSError as e:
                emit(f"{now()} UDP-> {addr} {desc} failed: {e}")
        for addr, desc in sent:
            emit(f"{now()} UDP-> {addr[0]}:{addr[1]} {desc}")


def _nat_response(msg, addr, local_ip="127.0.0.1"):
    """nncs response (big endian): type, client external port, client external IP, server local IP."""
    if len(msg) < 16:
        return None
    mtype = struct.unpack_from(">I", msg, 0)[0]
    return struct.pack(">I", mtype) + struct.pack(">I", addr[1]) + socket.inet_aton(addr[0]) + socket.inet_aton(local_ip)


NAT_GLOBAL_LAST = [0.0]


def udp_server(port, bind_ip=None, advertise_ip=None):
    """NAT-check server (nncs1/2): udp port 10025/10125 speak the NNCS protocol; 33334/33335 are sinkholes."""
    bind_ip = bind_ip or SERVER_ADDRESS
    advertise_ip = advertise_ip or (SERVER_ADDRESS if bind_ip in ("0.0.0.0", "") else bind_ip)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        s.bind((bind_ip, port))
    except OSError as e:
        emit(f"* UDP {bind_ip}:{port}: bind failed: {e}")
        return
    alt = None
    if port in (10025, 10125):
        alt = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        alt.bind((bind_ip, 0))  # replies for types 2/3/102 come from a different port
    emit(f"* listening UDP {bind_ip}:{port} (NAT-check/probes, advertises {advertise_ip})")
    while True:
        try:
            data, addr = s.recvfrom(65535)
        except OSError:
            break
        if len(data) >= 4:
            mt = struct.unpack_from(">I", data, 0)[0]
        else:
            mt = -1
        emit(f"{now()} UDP{bind_ip}:{port}<- {addr[0]}:{addr[1]} {len(data)}B type={mt}: {data.hex()}")
        if port in (33334, 33335):
            # Unknown NNCS ports: 16-byte probes are sinkholed; the later 2-byte probes echo.
            if len(data) <= 4:
                try:
                    s.sendto(data, addr)
                    emit(f"{now()} UDP{bind_ip}:{port}-> {addr[0]}:{addr[1]} echo {len(data)}B")
                except OSError as e:
                    emit(f"{now()} UDP{bind_ip}:{port}-> {addr} echo failed: {e}")
            continue
        resp = _nat_response(data, addr, advertise_ip)
        if resp is None:
            continue
        now_m = time.monotonic()
        if port in (10025, 10125):
            with NAT_OUT_LOCK:
                NAT_PENDING_ENDPOINTS.append((now_m, addr[0], addr[1]))
                if len(NAT_PENDING_ENDPOINTS) > 32:
                    del NAT_PENDING_ENDPOINTS[:-32]
        key = (addr, mt)
        if now_m - NAT_SEEN.get(key, 0.0) < 0.05:
            continue
        NAT_SEEN[key] = now_m
        use_alt = mt in (2, 3, 102)
        sock = alt if use_alt and alt else s
        desc = f"resp type={mt} from {bind_ip}:{port} via {'alt' if sock is alt else 'main'}"
        order = {101: 0, 102: 1, 103: 2}.get(mt, 5)
        with NAT_OUT_LOCK:
            NAT_GLOBAL_LAST[0] = time.monotonic()
            NAT_OUT.append((order, sock, resp, addr, desc))


def _http_send(conn, status, content_type, body, extra_headers=None):
    reason = {200: "OK", 201: "Created", 400: "Bad Request", 401: "Unauthorized", 404: "Not Found",
              405: "Method Not Allowed", 409: "Conflict", 413: "Payload Too Large",
              429: "Too Many Requests", 500: "Internal Server Error"}.get(status, "OK")
    headers = [
        f"HTTP/1.1 {status} {reason}",
        f"Content-Type: {content_type}",
        f"Content-Length: {len(body)}",
        "Cache-Control: no-store",
        "X-Content-Type-Options: nosniff",
        "Connection: close",
    ]
    for k, v in (extra_headers or {}).items():
        headers.append(f"{k}: {v}")
    conn.sendall(("\r\n".join(headers) + "\r\n\r\n").encode() + body)


def _http_json(conn, status, obj, extra_headers=None):
    body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
    _http_send(conn, status, "application/json; charset=utf-8", body, extra_headers)


def _http_error(conn, status, msg):
    _http_json(conn, status, {"ok": False, "error": msg})


def _auth_bearer(headers):
    hdr = headers.get("authorization", "")
    if hdr.lower().startswith("bearer "):
        return hdr[7:].strip()
    return ""


def _presence_name(store, pid):
    try:
        acct = store.get_account(int(pid))
    except Exception:
        acct = None
    if acct:
        name = str(acct.get("nickname") or acct.get("username") or "").strip()
        if name:
            return name[:31]
    text = str(pid)
    return f"Jugador {text[-4:]}" if text else "Jugador"


def account_presence_payload(pid):
    """Current room/ranked state for one authenticated PID (used by the Linux launcher's Discord presence)."""
    try:
        pid = int(pid)
    except (TypeError, ValueError):
        return {"ok": True, "online": False, "in_session": False, "ranked": False, "gid": None,
                "room_name": "", "participant_count": 0, "participants": [], "opponents": []}
    with LOCK:
        online = pid in CONNECTIONS
        found = []
        for gid, sess in MATCH_SESSIONS.items():
            parts = list(MATCH_PARTICIPANTS.get(gid) or [])
            if pid in parts:
                found.append((gid, sess, parts))
    if not found:
        return {"ok": True, "pid": str(pid), "online": online, "in_session": False, "ranked": False,
                "gid": None, "room_name": "", "participant_count": 0, "participants": [], "opponents": []}
    found.sort(key=lambda item: (not bool(getattr(item[1], "ranked", False)), int(item[0])))
    gid, sess, parts = found[0]
    store = ensure_store()
    participants = [{"pid": str(p), "name": _presence_name(store, p)} for p in parts]
    opponents = [p["name"] for p in participants if str(p["pid"]) != str(pid)]
    room_name = str(getattr(sess, "description", "") or "").strip() or f"Sala {gid}"
    return {
        "ok": True,
        "pid": str(pid),
        "online": online,
        "in_session": True,
        "ranked": bool(getattr(sess, "ranked", False)),
        "gid": gid,
        "room_name": room_name[:80],
        "participant_count": len(participants),
        "participants": participants,
        "opponents": opponents,
    }


def community_payload():
    with LOCK:
        cfg = dict(SERVER_CONFIG)
        players = len(CONNECTIONS)
        sessions = list(MATCH_SESSIONS.items())
        participants = {gid: list(MATCH_PARTICIPANTS.get(gid, [])) for gid, _ in sessions}
    public_rooms = []
    for gid, sess in sessions:
        if not getattr(sess, "open_participation", False):
            continue
        public_rooms.append({
            "gid": gid,
            "name": str(getattr(sess, "description", "") or f"Sala {gid}")[:80],
            "description": str(getattr(sess, "description", "") or "")[:160],
            "num_participants": len(participants.get(gid, [])),
            "max_participants": int(getattr(sess, "max_participants", 0) or 0),
            "game_mode": int(getattr(sess, "game_mode", 0) or 0),
        })
    return {
        "ok": True,
        "name": cfg.get("server_name", "p4au-private"),
        "motd": cfg.get("motd", ""),
        "uptime_seconds": int(time.time() - SERVER_STARTED_AT),
        "players_online": players,
        "rooms_online": len(sessions),
        "public_rooms": public_rooms,
        "nncs_ips": list(cfg.get("nncs_ips") or []),
        "nex_port": int(cfg.get("nex_port", SERVER_PORT)),
        "require_accounts": bool(cfg.get("require_accounts", False)),
        "accounts_enabled": True,
    }


def metrics_text():
    st = stats_snapshot()
    with LOCK:
        players = len(CONNECTIONS)
        rooms = len(MATCH_SESSIONS)
        ds_objects = len(DATASTORE_META)
        ds_bytes = sum(len(v) for v in DATASTORE.values())
    lines = [
        "# HELP p4au_players_online Current secure NEX connections.",
        "# TYPE p4au_players_online gauge",
        f"p4au_players_online {players}",
        "# HELP p4au_rooms_online Current matchmake rooms.",
        "# TYPE p4au_rooms_online gauge",
        f"p4au_rooms_online {rooms}",
        "# HELP p4au_datastore_objects Persisted DataStore objects.",
        "# TYPE p4au_datastore_objects gauge",
        f"p4au_datastore_objects {ds_objects}",
        "# HELP p4au_datastore_bytes Persisted DataStore bytes.",
        "# TYPE p4au_datastore_bytes gauge",
        f"p4au_datastore_bytes {ds_bytes}",
        "# HELP p4au_uptime_seconds Server uptime.",
        "# TYPE p4au_uptime_seconds gauge",
        f"p4au_uptime_seconds {int(time.time() - SERVER_STARTED_AT)}",
    ]
    for key in ("tcp_connections_total", "tcp_connections_active", "rmc_requests", "rmc_errors",
                "auth_ok", "auth_rejected", "rooms_created", "rooms_joined",
                "referee_rounds_started", "referee_rounds_ended", "datastore_uploads",
                "datastore_downloads", "account_registrations", "account_logins"):
        val = st.get(key, 0)
        lines.append(f"# TYPE p4au_{key} counter")
        lines.append(f"p4au_{key} {val}")
    for key, count in sorted((st.get("rmc_unhandled") or {}).items()):
        try:
            proto, method = key.split(":", 1)
        except ValueError:
            proto, method = key, "0"
        lines.append(f'p4au_rmc_unhandled_total{{protocol="{proto}",method="{method}"}} {count}')
    try:
        store = ensure_store()
        lines.append(f"# TYPE p4au_accounts gauge")
        lines.append(f"p4au_accounts {len(store.list_accounts(100000))}")
        lines.append(f"# TYPE p4au_bans gauge")
        lines.append(f"p4au_bans {len(store.list_bans())}")
    except Exception:
        pass
    return "\n".join(lines) + "\n"


def handle_http(conn, rfile, head, rest, headers, addr, peer):
    lines = head.split(b"\r\n")
    parts = lines[0].decode("latin1").split()
    if len(parts) < 2:
        conn.sendall(b"HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n")
        return
    method, path = parts[0], parts[1]
    max_store = int(SERVER_CONFIG.get("max_datastore_object_bytes", 16 * 1024 * 1024) or 0)
    max_save = int(SERVER_CONFIG.get("max_save_bytes", 16 * 1024 * 1024) or 0)
    max_body = max(2 * 1024 * 1024, max_store + 2 * 1024 * 1024, max_save + 2 * 1024 * 1024)
    try:
        length = int(headers.get("content-length", "0") or "0")
    except ValueError:
        _http_error(conn, 400, "content-length inválido")
        return
    if length < 0 or length > max_body:
        emit(f"{now()} HTTP  {peer} rejected body length={length} > {max_body}")
        _http_error(conn, 413, "cuerpo demasiado grande")
        return
    if headers.get("expect", "").lower() == "100-continue":
        conn.sendall(b"HTTP/1.1 100 Continue\r\n\r\n")
    body = rest
    while len(body) < length:
        chunk = conn.recv(min(65536, length - len(body)))
        if not chunk:
            break
        body += chunk
    body = body[:length] if length else b""
    emit(f"{now()} HTTP  {peer} {method} {path} body={len(body)}B")
    for k in ("host", "content-length", "content-type", "expect", "user-agent"):
        if k in headers:
            emit(f"    {k}: {headers[k]}")
    clean_path = path.split("?", 1)[0]
    try:
        if clean_path == "/api/health":
            if method != "GET":
                return _http_error(conn, 405, "method not allowed")
            with LOCK:
                players = len(CONNECTIONS)
                rooms = len(MATCH_SESSIONS)
            return _http_json(conn, 200, {
                "ok": True, "service": "p4au-nex", "uptime_seconds": int(time.time() - SERVER_STARTED_AT),
                "players_online": players, "rooms_online": rooms,
                "database": str(STORE_PATH),
            })
        if clean_path == "/api/community":
            if method != "GET":
                return _http_error(conn, 405, "method not allowed")
            return _http_json(conn, 200, community_payload())
        if clean_path == "/api/metrics":
            if method != "GET":
                return _http_error(conn, 405, "method not allowed")
            return _http_send(conn, 200, "text/plain; version=0.0.4; charset=utf-8",
                              metrics_text().encode("utf-8"))
        if clean_path in ("/api/account/register", "/api/account/login", "/api/account/logout"):
            if method != "POST":
                return _http_error(conn, 405, "method not allowed")
            try:
                payload = json.loads(body.decode("utf-8") or "{}")
                if not isinstance(payload, dict):
                    raise ValueError("objeto JSON esperado")
            except Exception as e:
                return _http_error(conn, 400, f"JSON inválido: {e}")
            store = ensure_store()
            if clean_path == "/api/account/register":
                try:
                    acct = store.create_account(
                        str(payload.get("username", "")),
                        str(payload.get("password", "")),
                        payload.get("nickname"),
                    )
                except StoreError as e:
                    return _http_error(conn, 409, str(e))
                token = store.create_session(acct["pid"])
                record_stat("account_registrations")
                try:
                    store.audit(f"pid:{acct['pid']}", "account_register", str(acct["pid"]), acct["username"])
                except Exception:
                    pass
                emit(f"{now()} ACCT  register pid={acct['pid']} username={acct['username']!r} "
                     f"peer={peer}")
                return _http_json(conn, 200, {
                    "ok": True, "pid": str(acct["pid"]), "username": acct["username"],
                    "nickname": acct["nickname"], "token": token,
                })
            if clean_path == "/api/account/login":
                acct = store.authenticate_account(str(payload.get("username", "")),
                                                  str(payload.get("password", "")))
                if acct is None:
                    return _http_error(conn, 401, "usuario o contraseña incorrectos")
                token = store.create_session(acct["pid"])
                record_stat("account_logins")
                emit(f"{now()} ACCT  login pid={acct['pid']} username={acct['username']!r} peer={peer}")
                return _http_json(conn, 200, {
                    "ok": True, "pid": str(acct["pid"]), "username": acct["username"],
                    "nickname": acct["nickname"], "token": token,
                })
            token = _auth_bearer(headers)
            store.revoke_session(token)
            return _http_json(conn, 200, {"ok": True})
        if clean_path == "/api/account/me":
            if method != "GET":
                return _http_error(conn, 405, "method not allowed")
            store = ensure_store()
            acct = store.verify_session(_auth_bearer(headers))
            if not acct:
                return _http_error(conn, 401, "token inválido")
            return _http_json(conn, 200, {
                "ok": True, "pid": str(acct["pid"]), "username": acct["username"],
                "nickname": acct["nickname"],
            })
        if clean_path == "/api/account/presence":
            if method != "GET":
                return _http_error(conn, 405, "method not allowed")
            store = ensure_store()
            acct = store.verify_session(_auth_bearer(headers))
            if not acct:
                return _http_error(conn, 401, "token inválido")
            return _http_json(conn, 200, account_presence_payload(int(acct["pid"])))
        if clean_path == "/api/friends":
            store = ensure_store()
            acct = store.verify_session(_auth_bearer(headers))
            if not acct:
                return _http_error(conn, 401, "token inválido")
            pid = int(acct["pid"])

            def friends_response(extra=None):
                friends = store.list_friends(pid)
                incoming, outgoing = store.list_friend_requests(pid)
                with LOCK:
                    online_pids = set(CONNECTIONS.keys())
                for item in friends + incoming + outgoing:
                    fp = int(item["pid"])
                    item["pid"] = str(fp)
                    item["online"] = fp in online_pids
                    item["name"] = item.get("nickname") or item.get("username") or str(fp)
                    item["username"] = item.get("username") or ""
                    item["created_at"] = float(item.get("created_at") or 0)
                out = {"ok": True, "pid": str(pid), "friends": friends,
                       "incoming": incoming, "outgoing": outgoing}
                if extra:
                    out.update(extra)
                return out

            if method == "GET":
                return _http_json(conn, 200, friends_response())
            if method != "POST":
                return _http_error(conn, 405, "method not allowed")
            try:
                payload = json.loads(body.decode("utf-8") or "{}")
                if not isinstance(payload, dict):
                    raise ValueError("objeto JSON esperado")
            except Exception as e:
                return _http_error(conn, 400, f"JSON inválido: {e}")
            action = str(payload.get("action", "")).strip().lower()
            target = None
            if payload.get("pid"):
                try:
                    target = store.get_account(int(payload["pid"]))
                except (TypeError, ValueError):
                    target = None
            elif payload.get("username"):
                try:
                    target = store.get_account_by_username(str(payload["username"]).strip())
                except Exception:
                    target = None
            if action in ("add", "remove", "accept", "deny", "cancel") and not target:
                return _http_error(conn, 404, "usuario no encontrado")
            try:
                if action == "add":
                    if int(target["pid"]) == pid:
                        return _http_error(conn, 400, "no puedes añadirte a ti mismo")
                    status = store.add_friend_request(pid, int(target["pid"]))
                    emit(f"{now()} FRND  request pid={pid} -> {target['pid']} status={status}")
                    return _http_json(conn, 200, friends_response({
                        "message": "Solicitud enviada." if status == "pending" else "Ahora sois amigos."}))
                if action == "accept":
                    store.accept_friend_request(pid, int(target["pid"]))
                    emit(f"{now()} FRND  accept pid={pid} <- {target['pid']}")
                    return _http_json(conn, 200, friends_response({"message": "Solicitud aceptada."}))
                if action in ("deny", "cancel"):
                    if action == "deny":
                        store.remove_friend(int(target["pid"]), pid)
                    else:
                        store.remove_friend(pid, int(target["pid"]))
                    emit(f"{now()} FRND  {action} pid={pid} target={target['pid']}")
                    return _http_json(conn, 200, friends_response({"message": "Solicitud eliminada."}))
                if action == "remove":
                    store.remove_friend(pid, int(target["pid"]))
                    emit(f"{now()} FRND  remove pid={pid} target={target['pid']}")
                    return _http_json(conn, 200, friends_response({"message": "Amigo eliminado."}))
            except StoreError as e:
                return _http_error(conn, 400, str(e))
            return _http_error(conn, 400, "acción de amigos no válida")
        if clean_path in ("/api/account/save", "/api/account/save/download"):
            store = ensure_store()
            acct = store.verify_session(_auth_bearer(headers))
            if not acct:
                return _http_error(conn, 401, "token inválido")
            pid = int(acct["pid"])
            if clean_path == "/api/account/save/download":
                if method != "GET":
                    return _http_error(conn, 405, "method not allowed")
                found = store.get_account_save_data(pid)
                if not found:
                    return _http_error(conn, 404, "sin guardado en el servidor")
                data, meta = found
                emit(f"{now()} SAVE  download pid={pid} {len(data)}B (sha256 {meta['sha256'][:12]})")
                return _http_send(conn, 200, "application/zip", data, {
                    "X-Save-Sha256": meta["sha256"],
                    "X-Save-Updated-At": str(int(meta["updated_at"])),
                })
            if method == "GET":
                meta = store.get_account_save_meta(pid)
                out = {"ok": True, "exists": bool(meta)}
                if meta:
                    out.update(meta)
                return _http_json(conn, 200, out)
            if method == "POST":
                raw = body
                if not raw:
                    return _http_error(conn, 400, "guardado vacío")
                if max_save > 0 and len(raw) > max_save:
                    return _http_error(conn, 413, "guardado demasiado grande")
                meta = store.put_account_save(pid, raw)
                emit(f"{now()} SAVE  upload pid={pid} {len(raw)}B (sha256 {meta['sha256'][:12]})")
                out = {"ok": True, "exists": True}
                out.update(meta)
                return _http_json(conn, 200, out)
            return _http_error(conn, 405, "method not allowed")
        if clean_path.startswith("/datastore/"):
            try:
                did = int(clean_path.rsplit("/", 1)[1])
            except ValueError:
                did = -1
            if did <= 0:
                return _http_error(conn, 404, "objeto no encontrado")
            if method == "POST":
                ctype = headers.get("content-type", "")
                raw = body
                if "multipart/form-data" in ctype:
                    bpos = ctype.find("boundary=")
                    if bpos >= 0:
                        boundary = ctype[bpos + 9:].split(";", 1)[0].strip().strip('"').encode()
                        hdr_end = body.find(b"\r\n\r\n")
                        if hdr_end >= 0:
                            start = hdr_end + 4
                            end = body.find(b"\r\n--" + boundary, start)
                            if end >= 0:
                                raw = body[start:end]
                if max_store > 0 and len(raw) > max_store:
                    emit(f"{now()} DS    HTTP upload rejected id={did}: {len(raw)} > {max_store}")
                    return _http_error(conn, 413, "objeto DataStore demasiado grande")
                with LOCK:
                    if did not in DATASTORE_META:
                        emit(f"{now()} DS    HTTP upload rejected unknown id={did}")
                        return _http_error(conn, 404, "id DataStore desconocido")
                    DATASTORE[did] = raw
                    meta = DATASTORE_META.setdefault(did, {})
                    meta.setdefault("size", len(raw))
                    meta["received"] = len(raw)
                    if not meta.get("pending"):
                        try:
                            ensure_store().save_datastore_object(did, _ds_meta_for_db(meta), raw)
                        except Exception as e:
                            emit(f"{now()} DS    HTTP persist error: {e}")
                    # pending objects are persisted atomically by CompletePostObject(success=True)
                record_stat("datastore_uploads")
                emit(f"{now()} DS    HTTP stored id={did} {len(body)}B -> {len(raw)}B "
                     f"(sha1 {hashlib.sha1(raw).hexdigest()[:12]})")
                return _http_send(conn, 200, "text/plain", b"")
            with LOCK:
                data = DATASTORE.get(did)
            if data is None:
                return _http_error(conn, 404, "objeto no encontrado")
            record_stat("datastore_downloads")
            emit(f"{now()} DS    HTTP served id={did} {len(data)}B")
            return _http_send(conn, 200, "application/octet-stream", data)
        emit(f"{now()} HTTP  {peer} unhandled {method} {path}")
        return _http_error(conn, 404, "not found")
    except Exception as e:
        emit(f"{now()} HTTP  {peer} handler error: {e}")
        return _http_error(conn, 500, "internal error")
    finally:
        try:
            rfile.close()
        except OSError:
            pass


def websocket_session(conn, addr):
    peer = f"{addr[0]}:{addr[1]}"
    rfile = conn.makefile("rb")
    req = b""
    while b"\r\n\r\n" not in req and len(req) < 65536:
        chunk = conn.recv(4096)
        if not chunk:
            break
        req += chunk
    if not req:
        emit(f"{now()} TCP  {peer} closed before request")
        return
    head, sep, rest = req.partition(b"\r\n\r\n")
    headers = {}
    lines = head.split(b"\r\n")
    for line in lines[1:]:
        if b":" in line:
            k, v = line.split(b":", 1)
            headers[k.strip().lower().decode("latin1")] = v.strip().decode("latin1")
    emit(f"{now()} HTTP<- {peer} {len(req)}B:")
    for line in lines:
        emit(f"    {line.decode('latin1')}")
    if "upgrade" not in headers or "websocket" not in headers.get("upgrade", "").lower():
        handle_http(conn, rfile, head, rest, headers, addr, peer)
        return
    key = headers.get("sec-websocket-key", "")
    proto = headers.get("sec-websocket-protocol", "NEX")
    accept = base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()
    resp = (
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"Sec-WebSocket-Accept: {accept}\r\n"
        + (f"Sec-WebSocket-Protocol: {proto.split(',')[0].strip()}\r\n" if proto else "")
        + "\r\n"
    )
    conn.sendall(resp.encode())
    emit(f"{now()} HTTP-> {peer} 101 Switching Protocols (protocol {proto!r}, accept {accept})")

    session = PrudpSession(conn, addr)
    try:
        if rest:
            session.handle_bytes(rest)

        while True:
            try:
                frame = ws_read_frame(rfile)
            except ValueError as e:
                emit(f"{now()} WS   {peer} protocol error: {e}")
                try:
                    ws_send(conn, 0x8, b"\x03\xf1")
                except Exception:
                    pass
                break
            if frame is None:
                emit(f"{now()} WS   {peer} connection closed")
                break
            fin, opcode, masked, payload = frame
            names = {0x0: "continuation", 0x1: "text", 0x2: "binary", 0x8: "close", 0x9: "ping", 0xA: "pong"}
            name = names.get(opcode, f"op{opcode}")
            emit(f"{now()} WS<- {peer} {name} fin={int(fin)} masked={int(masked)} {len(payload)}B")
            if opcode in (0x0, 0x2):
                try:
                    session.handle_bytes(payload)
                except Exception as e:
                    emit(f"{now()} PRUDP  decode error: {e}")
                    hexdump("  bad payload", payload, 256)
                    break
            elif opcode == 0x9:
                ws_send(conn, 0xA, payload)
            elif opcode == 0x8:
                ws_send(conn, 0x8, b"")
                break
    finally:
        session.cleanup()
        try:
            rfile.close()
        except OSError:
            pass


def tcp_handle(conn, addr):
    peer = f"{addr[0]}:{addr[1]}"
    ip = addr[0]
    max_per_ip = int(SERVER_CONFIG.get("max_connections_per_ip", 32) or 0)
    with LOCK:
        if max_per_ip > 0 and ACTIVE_BY_IP[ip] >= max_per_ip:
            emit(f"{now()} TCP  {peer} rejected: per-IP connection limit ({max_per_ip})")
            try:
                conn.close()
            except OSError:
                pass
            return
        ACTIVE_BY_IP[ip] += 1
        STATS["tcp_connections_total"] = STATS.get("tcp_connections_total", 0) + 1
        STATS["tcp_connections_active"] = STATS.get("tcp_connections_active", 0) + 1
    emit(f"{now()} TCP  {peer} connected")
    try:
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        try:
            conn.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
            for opt, val in ((getattr(socket, "TCP_KEEPIDLE", None), 30),
                             (getattr(socket, "TCP_KEEPINTVL", None), 10),
                             (getattr(socket, "TCP_KEEPCNT", None), 3)):
                if opt is not None:
                    conn.setsockopt(socket.IPPROTO_TCP, opt, val)
        except OSError:
            pass
        websocket_session(conn, addr)
    except (OSError, ValueError) as e:
        emit(f"{now()} TCP  {peer} error: {e}")
    except Exception as e:
        emit(f"{now()} TCP  {peer} unexpected error: {e}")
    finally:
        utils_close = getattr(conn, "close", None)
        try:
            if utils_close:
                utils_close()
        except OSError:
            pass
        with LOCK:
            ACTIVE_BY_IP[ip] = max(0, ACTIVE_BY_IP.get(ip, 1) - 1)
            if ACTIVE_BY_IP[ip] == 0:
                ACTIVE_BY_IP.pop(ip, None)
            STATS["tcp_connections_active"] = max(0, STATS.get("tcp_connections_active", 1) - 1)
        emit(f"{now()} TCP  {peer} closed")


def tcp_server(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        s.bind(("0.0.0.0", port))
    except OSError as e:
        emit(f"! cannot bind TCP {port}: {e}")
        return
    s.listen(128)
    emit(f"* listening TCP {port} (WebSocket/NEX private server)")

    def loop():
        while True:
            try:
                conn, addr = s.accept()
            except OSError:
                return
            threading.Thread(target=tcp_handle, args=(conn, addr), daemon=True).start()

    threading.Thread(target=loop, daemon=True).start()


def start_server(tcp_ports=None, log_path=None):
    """Start the NEX protocol listeners in background threads (used by main and the dedicated server)."""
    global LOG, SERVER_PORT, SERVER_STARTED_AT, STORE_PATH, STORE
    if tcp_ports is None:
        tcp_ports = [SERVER_PORT]
    tcp_ports = [int(p) for p in tcp_ports]
    if tcp_ports:
        SERVER_PORT = tcp_ports[0]
        SERVER_CONFIG["nex_port"] = SERVER_PORT
    SERVER_STARTED_AT = time.time()
    _ensure_log_writer()
    if log_path and log_path != "-":
        Path(log_path).parent.mkdir(parents=True, exist_ok=True)
        LOG = open(log_path, "a", buffering=1)
        emit(f"# server started {datetime.datetime.now().isoformat(timespec='seconds')} -> {log_path}")
    else:
        emit(f"# server started {datetime.datetime.now().isoformat(timespec='seconds')}")
    STORE_PATH = str(SERVER_CONFIG.get("database_file") or "private/p4au/dedicated.db")
    ds_dir = Path(str(SERVER_CONFIG.get("datastore_dir") or DS_DIR))
    try:
        STORE = Store(STORE_PATH, datastore_dir=ds_dir)
        for pid in SERVER_CONFIG.get("banned_pids") or []:
            try:
                if not STORE.is_banned(int(pid)):
                    STORE.add_ban(int(pid), "importado de config banned_pids", actor="config")
            except Exception:
                pass
        emit(f"* database: {STORE_PATH} ({len(STORE.list_accounts(100000))} account(s))")
    except Exception as e:
        emit(f"! cannot open database {STORE_PATH}: {e}")
        STORE = None
    for port in tcp_ports:
        tcp_server(port)
    load_datastore()
    emit(f"* datastore: {len(DATASTORE_META)} persisted object(s) loaded")
    threading.Thread(target=nat_flusher, daemon=True).start()
    nncs_ips = list(SERVER_CONFIG.get("nncs_ips") or ["127.0.0.1", "127.0.0.2"])
    if len(nncs_ips) < 2:
        nncs_ips = (nncs_ips + ["127.0.0.2"])[:2]
    if nncs_ips[0] == nncs_ips[1] and not str(SERVER_CONFIG.get("udp_bind_address") or "").strip():
        emit("! nncs_ips must contain two distinct addresses for the NAT check")
    dummy_ip = str(SERVER_CONFIG.get("udp_dummy_ip") or SERVER_ADDRESS)
    udp_bind = str(SERVER_CONFIG.get("udp_bind_address") or "").strip()
    for up in sorted({SERVER_PORT, 10025, 10125, 33334, 33335}):
        ips = nncs_ips[:2] if up in (10025, 10125) else [dummy_ip]
        if udp_bind:
            adv = SERVER_ADDRESS if SERVER_ADDRESS not in ("", "0.0.0.0") else nncs_ips[0]
            pairs = [(udp_bind, adv)]
        else:
            pairs = [(ip, ip) for ip in dict.fromkeys(ips)]
        for ip, adv in pairs:
            try:
                threading.Thread(target=udp_server, args=(up, ip, adv), daemon=True).start()
            except Exception as e:
                emit(f"* UDP {ip}:{up} thread failed: {e}")
    if not _HAVE_NEX:
        emit(f"! NintendoClients/deps missing ({_NEX_IMPORT_ERROR}); NEX authentication/RMC will not work")
    emit("* server ready. Point the game here with NX_NET_DNS.")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tcp", default="8080", help="comma/range TCP ports (default 8080)")
    ap.add_argument("--log", default="private/p4au/online_server.log",
                    help="log file (default private/p4au/online_server.log)")
    args = ap.parse_args()
    ports = []
    for part in filter(None, args.tcp.replace(" ", "").split(",")):
        if "-" in part:
            a, b = part.split("-", 1)
            ports.extend(range(int(a), int(b) + 1))
        else:
            ports.append(int(part))
    if not ports:
        ports = [SERVER_PORT]
    start_server(ports, args.log)
    try:
        threading.Event().wait()
    except KeyboardInterrupt:
        emit("# server stopped")


if __name__ == "__main__":
    main()
