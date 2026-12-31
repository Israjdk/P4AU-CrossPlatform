#!/usr/bin/env python3
"""SQLite persistence for the P4AU private/dedicated online server.

Keeps accounts, login tokens, bans, DataStore objects, Ranking2 data, MatchmakeReferee
rounds/stats and the admin audit trail in one transactional database. The old JSON+blob
DataStore is migrated automatically the first time the database is opened.
"""
from __future__ import annotations

import hashlib
import hmac
import json
import re
import secrets
import sqlite3
import threading
import time
from pathlib import Path

# All player identities (registered accounts and launcher local PIDs) use random generic PIDs in
# [0x4000000000000000, 0x7fffffffffffffff] instead of the old game-integrated/sequential IDs.
GENERIC_PID_PREFIX = 0x4000000000000000
USERNAME_RE = re.compile(r"^[A-Za-z0-9_.-]{3,24}$")
PBKDF2_ITERATIONS = 120_000
SESSION_TTL = 30 * 24 * 3600


class StoreError(ValueError):
    pass


def hash_password(password: str, salt: bytes | None = None, iterations: int = PBKDF2_ITERATIONS) -> str:
    if not isinstance(password, str):
        raise StoreError("password inválida")
    salt = salt or secrets.token_bytes(16)
    digest = hashlib.pbkdf2_hmac("sha256", password.encode("utf-8"), salt, iterations)
    return f"pbkdf2_sha256${iterations}${salt.hex()}${digest.hex()}"


def verify_password(password: str, encoded: str) -> bool:
    try:
        scheme, iter_s, salt_s, digest_s = encoded.split("$", 3)
        if scheme != "pbkdf2_sha256":
            return False
        digest = hashlib.pbkdf2_hmac("sha256", password.encode("utf-8"), bytes.fromhex(salt_s), int(iter_s))
        return hmac.compare_digest(digest.hex(), digest_s)
    except Exception:
        return False


def _token_hash(token: str) -> str:
    return hashlib.sha256(token.encode("utf-8")).hexdigest()


def new_generic_pid() -> int:
    """Random 62-bit PID with the generic prefix (collision probability ~1/4.6e18)."""
    return int(GENERIC_PID_PREFIX | secrets.randbits(62))


def _normalize_username(username: str) -> str:
    username = (username or "").strip()
    if not USERNAME_RE.fullmatch(username):
        raise StoreError("usuario inválido (3-24 caracteres: letras, números, . _ -)")
    return username


def _normalize_nickname(nickname: str | None, fallback: str) -> str:
    nickname = (nickname or "").strip() or fallback
    return nickname[:31]


class Store:
    def __init__(self, path: str | Path, datastore_dir: str | Path | None = None):
        self.path = Path(path)
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.lock = threading.RLock()
        self.db = sqlite3.connect(str(self.path), check_same_thread=False, timeout=15.0)
        self.db.row_factory = sqlite3.Row
        with self.lock:
            self.db.execute("PRAGMA journal_mode=WAL")
            self.db.execute("PRAGMA synchronous=NORMAL")
            self.db.execute("PRAGMA foreign_keys=ON")
        self._init_schema()
        if datastore_dir:
            self.migrate_legacy_datastore(Path(datastore_dir))

    def close(self):
        with self.lock:
            try:
                self.db.close()
            except Exception:
                pass

    def _init_schema(self):
        with self.lock:
            self.db.executescript(
                """
                CREATE TABLE IF NOT EXISTS accounts (
                    pid INTEGER PRIMARY KEY,
                    username TEXT NOT NULL UNIQUE COLLATE NOCASE,
                    nickname TEXT NOT NULL,
                    password_hash TEXT NOT NULL,
                    created_at REAL NOT NULL,
                    last_seen REAL,
                    notes TEXT NOT NULL DEFAULT ''
                );
                CREATE TABLE IF NOT EXISTS account_sessions (
                    token_hash TEXT PRIMARY KEY,
                    pid INTEGER NOT NULL,
                    created_at REAL NOT NULL,
                    expires_at REAL NOT NULL,
                    FOREIGN KEY(pid) REFERENCES accounts(pid) ON DELETE CASCADE
                );
                CREATE TABLE IF NOT EXISTS account_saves (
                    pid INTEGER PRIMARY KEY,
                    data BLOB NOT NULL,
                    size INTEGER NOT NULL,
                    sha256 TEXT NOT NULL,
                    updated_at REAL NOT NULL,
                    FOREIGN KEY(pid) REFERENCES accounts(pid) ON DELETE CASCADE
                );
                CREATE TABLE IF NOT EXISTS bans (
                    pid INTEGER PRIMARY KEY,
                    reason TEXT NOT NULL DEFAULT '',
                    expires_at REAL,
                    created_by TEXT NOT NULL DEFAULT 'admin',
                    created_at REAL NOT NULL
                );
                CREATE TABLE IF NOT EXISTS datastore (
                    id INTEGER PRIMARY KEY,
                    meta TEXT NOT NULL,
                    blob BLOB NOT NULL
                );
                CREATE TABLE IF NOT EXISTS ranking_common (
                    pid INTEGER NOT NULL,
                    unique_id INTEGER NOT NULL,
                    username TEXT NOT NULL,
                    mii BLOB NOT NULL DEFAULT x'',
                    binary_data BLOB NOT NULL DEFAULT x'',
                    updated_at REAL NOT NULL,
                    PRIMARY KEY(pid, unique_id)
                );
                CREATE TABLE IF NOT EXISTS ranking_scores (
                    category INTEGER NOT NULL,
                    unique_id INTEGER NOT NULL,
                    pid INTEGER NOT NULL,
                    score INTEGER NOT NULL,
                    misc INTEGER NOT NULL DEFAULT 0,
                    updated_at REAL NOT NULL,
                    PRIMARY KEY(category, unique_id, pid)
                );
                CREATE TABLE IF NOT EXISTS referee_rounds (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    gid INTEGER NOT NULL DEFAULT 0,
                    category INTEGER NOT NULL DEFAULT 0,
                    state INTEGER NOT NULL DEFAULT 0,
                    pids TEXT NOT NULL DEFAULT '[]',
                    results TEXT NOT NULL DEFAULT '[]',
                    created_at REAL NOT NULL,
                    ended_at REAL
                );
                CREATE TABLE IF NOT EXISTS referee_stats (
                    pid INTEGER NOT NULL,
                    category INTEGER NOT NULL,
                    unique_id INTEGER NOT NULL DEFAULT 0,
                    recent_disconnection INTEGER NOT NULL DEFAULT 0,
                    recent_violation INTEGER NOT NULL DEFAULT 0,
                    recent_mismatch INTEGER NOT NULL DEFAULT 0,
                    recent_win INTEGER NOT NULL DEFAULT 0,
                    recent_loss INTEGER NOT NULL DEFAULT 0,
                    recent_draw INTEGER NOT NULL DEFAULT 0,
                    total_disconnect INTEGER NOT NULL DEFAULT 0,
                    total_violation INTEGER NOT NULL DEFAULT 0,
                    total_mismatch INTEGER NOT NULL DEFAULT 0,
                    total_win INTEGER NOT NULL DEFAULT 0,
                    total_loss INTEGER NOT NULL DEFAULT 0,
                    total_draw INTEGER NOT NULL DEFAULT 0,
                    rating_value INTEGER NOT NULL DEFAULT 1500,
                    updated_at REAL NOT NULL,
                    PRIMARY KEY(pid, category)
                );
                CREATE TABLE IF NOT EXISTS friends (
                    pid INTEGER NOT NULL,
                    friend_pid INTEGER NOT NULL,
                    status TEXT NOT NULL DEFAULT 'pending',
                    created_at REAL NOT NULL,
                    updated_at REAL NOT NULL,
                    PRIMARY KEY(pid, friend_pid)
                );
                CREATE TABLE IF NOT EXISTS admin_audit (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    ts REAL NOT NULL,
                    actor TEXT NOT NULL DEFAULT 'admin',
                    action TEXT NOT NULL,
                    target TEXT NOT NULL DEFAULT '',
                    details TEXT NOT NULL DEFAULT ''
                );
                CREATE INDEX IF NOT EXISTS idx_ranking_scores_cat ON ranking_scores(category, score DESC);
                CREATE INDEX IF NOT EXISTS idx_referee_rounds_state ON referee_rounds(state);
                CREATE INDEX IF NOT EXISTS idx_audit_ts ON admin_audit(ts DESC);
                """
            )
            self.db.commit()

    # ---- helpers --------------------------------------------------------------------------------------------------
    def _now(self):
        return time.time()

    def _one(self, sql, args=()):
        with self.lock:
            return self.db.execute(sql, args).fetchone()

    def _all(self, sql, args=()):
        with self.lock:
            return self.db.execute(sql, args).fetchall()

    def _exec(self, sql, args=()):
        with self.lock:
            cur = self.db.execute(sql, args)
            self.db.commit()
            return cur

    # ---- DataStore (with legacy JSON/blob migration) --------------------------------------------------------------
    def migrate_legacy_datastore(self, directory: Path):
        meta_path = directory / "meta.json"
        if not meta_path.is_file():
            return
        with self.lock:
            existing = self.db.execute("SELECT COUNT(*) FROM datastore").fetchone()[0]
        if existing:
            return
        try:
            meta = json.loads(meta_path.read_text(encoding="utf-8"))
        except Exception:
            return
        if not isinstance(meta, dict):
            return
        for sid, m in meta.items():
            try:
                did = int(sid)
            except ValueError:
                continue
            blob_path = directory / f"{did}.bin"
            blob = blob_path.read_bytes() if blob_path.is_file() else b""
            self.save_datastore_object(did, m if isinstance(m, dict) else {}, blob)

    def load_datastore(self):
        rows = self._all("SELECT id, meta, blob FROM datastore ORDER BY id")
        out = {}
        for r in rows:
            try:
                meta = json.loads(r["meta"])
            except Exception:
                meta = {}
            out[int(r["id"])] = (meta, bytes(r["blob"] or b""))
        return out

    def save_datastore_object(self, data_id: int, meta: dict, blob: bytes, delete_ids=()):
        payload = json.dumps(meta, ensure_ascii=False)
        with self.lock:
            self.db.execute(
                "INSERT INTO datastore(id, meta, blob) VALUES(?, ?, ?) "
                "ON CONFLICT(id) DO UPDATE SET meta=excluded.meta, blob=excluded.blob",
                (int(data_id), payload, sqlite3.Binary(blob or b"")),
            )
            for old in delete_ids or ():
                old = int(old)
                if old != int(data_id):
                    self.db.execute("DELETE FROM datastore WHERE id=?", (old,))
            self.db.commit()

    def delete_datastore_object(self, data_id: int):
        with self.lock:
            cur = self.db.execute("DELETE FROM datastore WHERE id=?", (int(data_id),))
            self.db.commit()
            return cur.rowcount > 0

    def datastore_stats(self):
        row = self._one("SELECT COUNT(*) AS count, COALESCE(SUM(LENGTH(blob)), 0) AS bytes FROM datastore")
        return {"objects": int(row["count"]), "bytes": int(row["bytes"])}

    # ---- accounts/sessions ----------------------------------------------------------------------------------------
    def create_account(self, username: str, password: str, nickname: str | None = None, pid: int | None = None):
        username = _normalize_username(username)
        if not isinstance(password, str) or len(password) < 4:
            raise StoreError("la contraseña debe tener al menos 4 caracteres")
        if len(password) > 256:
            raise StoreError("contraseña demasiado larga")
        nickname = _normalize_nickname(nickname, username)
        now = self._now()
        with self.lock:
            if self.db.execute("SELECT 1 FROM accounts WHERE username=? COLLATE NOCASE", (username,)).fetchone():
                raise StoreError("el usuario ya existe")
            if pid is None:
                for _ in range(16):
                    candidate = new_generic_pid()
                    try:
                        self.db.execute(
                            "INSERT INTO accounts(pid, username, nickname, password_hash, created_at) "
                            "VALUES(?, ?, ?, ?, ?)",
                            (candidate, username, nickname, hash_password(password), now),
                        )
                        self.db.commit()
                        return self.get_account(candidate)
                    except sqlite3.IntegrityError:
                        self.db.rollback()
                        if self.db.execute("SELECT 1 FROM accounts WHERE username=? COLLATE NOCASE",
                                           (username,)).fetchone():
                            raise StoreError("el usuario ya existe")
                        continue
                raise StoreError("no se pudo generar un PID único para la cuenta")
            try:
                pid_int = int(pid)
            except (TypeError, ValueError):
                raise StoreError("pid inválido")
            if not (0 < pid_int < (1 << 63)):
                raise StoreError("pid fuera de rango")
            try:
                self.db.execute(
                    "INSERT INTO accounts(pid, username, nickname, password_hash, created_at) VALUES(?, ?, ?, ?, ?)",
                    (pid_int, username, nickname, hash_password(password), now),
                )
                self.db.commit()
            except sqlite3.IntegrityError:
                self.db.rollback()
                if self.db.execute("SELECT 1 FROM accounts WHERE username=? COLLATE NOCASE",
                                   (username,)).fetchone():
                    raise StoreError("el usuario ya existe")
                raise StoreError("el PID ya está en uso")
        return self.get_account(pid_int)

    def get_account(self, pid: int):
        row = self._one("SELECT * FROM accounts WHERE pid=?", (int(pid),))
        return dict(row) if row else None

    def get_account_by_username(self, username: str):
        row = self._one("SELECT * FROM accounts WHERE username=? COLLATE NOCASE", (username.strip(),))
        return dict(row) if row else None

    def authenticate_account(self, username: str, password: str):
        acct = self.get_account_by_username(username)
        if not acct or not verify_password(password or "", acct["password_hash"]):
            return None
        self.touch_account(acct["pid"])
        return acct

    def touch_account(self, pid: int):
        self._exec("UPDATE accounts SET last_seen=? WHERE pid=?", (self._now(), int(pid)))

    def set_account_password(self, pid: int, password: str):
        if not isinstance(password, str) or len(password) < 4:
            raise StoreError("la contraseña debe tener al menos 4 caracteres")
        cur = self._exec(
            "UPDATE accounts SET password_hash=? WHERE pid=?",
            (hash_password(password), int(pid)),
        )
        return cur.rowcount > 0

    def set_account_nickname(self, pid: int, nickname: str):
        nickname = _normalize_nickname(nickname, "Player")
        cur = self._exec("UPDATE accounts SET nickname=? WHERE pid=?", (nickname, int(pid)))
        return cur.rowcount > 0

    def delete_account(self, pid: int):
        with self.lock:
            self.db.execute("DELETE FROM account_sessions WHERE pid=?", (int(pid),))
            self.db.execute("DELETE FROM bans WHERE pid=?", (int(pid),))
            self.db.execute("DELETE FROM friends WHERE pid=? OR friend_pid=?", (int(pid), int(pid)))
            cur = self.db.execute("DELETE FROM accounts WHERE pid=?", (int(pid),))
            self.db.commit()
            return cur.rowcount > 0

    # ---- friends ------------------------------------------------------------------------------------------------
    def add_friend_request(self, pid: int, friend_pid: int):
        pid, friend_pid = int(pid), int(friend_pid)
        if pid == friend_pid:
            raise StoreError("no puedes añadirte a ti mismo")
        with self.lock:
            now = self._now()
            reverse = self.db.execute(
                "SELECT status FROM friends WHERE pid=? AND friend_pid=?", (friend_pid, pid)
            ).fetchone()
            if reverse is not None and reverse["status"] == "accepted":
                return "accepted"
            if reverse is not None and reverse["status"] == "pending":
                self.db.execute("UPDATE friends SET status='accepted', updated_at=? WHERE pid=? AND friend_pid=?",
                                (now, friend_pid, pid))
                self.db.execute(
                    "INSERT INTO friends(pid, friend_pid, status, created_at, updated_at) VALUES(?, ?, 'accepted', ?, ?) "
                    "ON CONFLICT(pid, friend_pid) DO UPDATE SET status='accepted', updated_at=excluded.updated_at",
                    (pid, friend_pid, now, now),
                )
                self.db.commit()
                return "accepted"
            existing = self.db.execute(
                "SELECT status FROM friends WHERE pid=? AND friend_pid=?", (pid, friend_pid)
            ).fetchone()
            if existing is not None and existing["status"] == "accepted":
                return "accepted"
            self.db.execute(
                "INSERT INTO friends(pid, friend_pid, status, created_at, updated_at) VALUES(?, ?, 'pending', ?, ?) "
                "ON CONFLICT(pid, friend_pid) DO UPDATE SET status='pending', updated_at=excluded.updated_at",
                (pid, friend_pid, now, now),
            )
            self.db.commit()
            return "pending"

    def accept_friend_request(self, pid: int, requester: int):
        pid, requester = int(pid), int(requester)
        with self.lock:
            row = self.db.execute(
                "SELECT status FROM friends WHERE pid=? AND friend_pid=?", (requester, pid)
            ).fetchone()
            if row is None or row["status"] != "pending":
                raise StoreError("no hay solicitud pendiente")
            now = self._now()
            self.db.execute("UPDATE friends SET status='accepted', updated_at=? WHERE pid=? AND friend_pid=?",
                            (now, requester, pid))
            self.db.execute(
                "INSERT INTO friends(pid, friend_pid, status, created_at, updated_at) VALUES(?, ?, 'accepted', ?, ?) "
                "ON CONFLICT(pid, friend_pid) DO UPDATE SET status='accepted', updated_at=excluded.updated_at",
                (pid, requester, now, now),
            )
            self.db.commit()

    def remove_friend(self, pid: int, other: int):
        with self.lock:
            self.db.execute("DELETE FROM friends WHERE (pid=? AND friend_pid=?) OR (pid=? AND friend_pid=?)",
                            (int(pid), int(other), int(other), int(pid)))
            self.db.commit()

    def list_friends(self, pid: int):
        rows = self._all(
            "SELECT f.friend_pid AS pid, a.username AS username, a.nickname AS nickname, f.created_at AS created_at "
            "FROM friends f LEFT JOIN accounts a ON a.pid=f.friend_pid "
            "WHERE f.pid=? AND f.status='accepted' ORDER BY COALESCE(a.nickname, CAST(f.friend_pid AS TEXT)) COLLATE NOCASE",
            (int(pid),),
        )
        return [dict(r) for r in rows]

    def list_friend_requests(self, pid: int):
        incoming = self._all(
            "SELECT f.pid AS pid, a.username AS username, a.nickname AS nickname, f.created_at AS created_at "
            "FROM friends f LEFT JOIN accounts a ON a.pid=f.pid "
            "WHERE f.friend_pid=? AND f.status='pending' ORDER BY f.created_at DESC",
            (int(pid),),
        )
        outgoing = self._all(
            "SELECT f.friend_pid AS pid, a.username AS username, a.nickname AS nickname, f.created_at AS created_at "
            "FROM friends f LEFT JOIN accounts a ON a.pid=f.friend_pid "
            "WHERE f.pid=? AND f.status='pending' ORDER BY f.created_at DESC",
            (int(pid),),
        )
        return [dict(r) for r in incoming], [dict(r) for r in outgoing]

    def friend_pids(self, pid: int):
        rows = self._all("SELECT friend_pid FROM friends WHERE pid=? AND status='accepted'", (int(pid),))
        return [int(r["friend_pid"]) for r in rows]

    # ---- cloud saves (account save folder as a zip archive) --------------------------------------------------------
    def get_account_save_meta(self, pid: int):
        row = self._one(
            "SELECT size, sha256, updated_at FROM account_saves WHERE pid=?", (int(pid),)
        )
        return dict(row) if row else None

    def get_account_save_data(self, pid: int):
        row = self._one(
            "SELECT data, size, sha256, updated_at FROM account_saves WHERE pid=?", (int(pid),)
        )
        if not row:
            return None
        return bytes(row["data"] or b""), {
            "size": int(row["size"]), "sha256": row["sha256"], "updated_at": float(row["updated_at"])
        }

    def put_account_save(self, pid: int, data: bytes):
        data = bytes(data or b"")
        sha = hashlib.sha256(data).hexdigest()
        now = self._now()
        with self.lock:
            self.db.execute(
                "INSERT INTO account_saves(pid, data, size, sha256, updated_at) VALUES(?, ?, ?, ?, ?) "
                "ON CONFLICT(pid) DO UPDATE SET data=excluded.data, size=excluded.size, "
                "sha256=excluded.sha256, updated_at=excluded.updated_at",
                (int(pid), sqlite3.Binary(data), len(data), sha, now),
            )
            self.db.commit()
        return {"size": len(data), "sha256": sha, "updated_at": now}

    def delete_account_save(self, pid: int):
        cur = self._exec("DELETE FROM account_saves WHERE pid=?", (int(pid),))
        return cur.rowcount > 0

    def update_account(self, pid: int, nickname: str | None = None, notes: str | None = None):
        updates, args = [], []
        if nickname is not None:
            updates.append("nickname=?")
            args.append(_normalize_nickname(nickname, "Player"))
        if notes is not None:
            updates.append("notes=?")
            args.append(str(notes)[:500])
        if not updates:
            return self.get_account(pid) is not None
        args.append(int(pid))
        cur = self._exec("UPDATE accounts SET " + ", ".join(updates) + " WHERE pid=?", args)
        return cur.rowcount > 0

    def list_accounts(self, limit: int = 500):
        rows = self._all(
            "SELECT a.pid, a.username, a.nickname, a.created_at, a.last_seen, a.notes, "
            "CASE WHEN EXISTS (SELECT 1 FROM account_sessions s WHERE s.pid=a.pid AND s.expires_at>=?) "
            "THEN 1 ELSE 0 END AS has_session "
            "FROM accounts a ORDER BY a.pid LIMIT ?",
            (self._now(), int(limit)),
        )
        return [dict(r) for r in rows]

    def create_session(self, pid: int, ttl: int = SESSION_TTL):
        token = secrets.token_urlsafe(32)
        now = self._now()
        with self.lock:
            self.db.execute("DELETE FROM account_sessions WHERE expires_at < ?", (now,))
            self.db.execute(
                "INSERT INTO account_sessions(token_hash, pid, created_at, expires_at) VALUES(?, ?, ?, ?)",
                (_token_hash(token), int(pid), now, now + int(ttl)),
            )
            self.db.commit()
        return token

    def verify_session(self, token: str):
        if not token:
            return None
        row = self._one(
            "SELECT a.* FROM account_sessions s JOIN accounts a ON a.pid=s.pid "
            "WHERE s.token_hash=? AND s.expires_at>=?",
            (_token_hash(token), self._now()),
        )
        return dict(row) if row else None

    def revoke_session(self, token: str):
        self._exec("DELETE FROM account_sessions WHERE token_hash=?", (_token_hash(token),))

    # ---- bans -----------------------------------------------------------------------------------------------------
    def add_ban(self, pid: int, reason: str = "", expires_at: float | None = None, actor: str = "admin"):
        self._exec(
            "INSERT INTO bans(pid, reason, expires_at, created_by, created_at) VALUES(?, ?, ?, ?, ?) "
            "ON CONFLICT(pid) DO UPDATE SET reason=excluded.reason, expires_at=excluded.expires_at, "
            "created_by=excluded.created_by, created_at=excluded.created_at",
            (int(pid), str(reason or ""), expires_at, str(actor or "admin"), self._now()),
        )

    def remove_ban(self, pid: int):
        cur = self._exec("DELETE FROM bans WHERE pid=?", (int(pid),))
        return cur.rowcount > 0

    def list_bans(self):
        rows = self._all("SELECT * FROM bans ORDER BY created_at DESC")
        return [dict(r) for r in rows]

    def is_banned(self, pid: int):
        row = self._one("SELECT * FROM bans WHERE pid=?", (int(pid),))
        if not row:
            return False
        exp = row["expires_at"]
        if exp is not None and float(exp) < self._now():
            self.remove_ban(pid)
            return False
        return True

    # ---- Ranking2 -------------------------------------------------------------------------------------------------
    # SQLite INTEGER is signed 64-bit while NEX sends u64 fields (unique_id, misc). Store them two's complement so
    # values >= 2^63 don't raise OverflowError, and convert them back to unsigned when reading.
    @staticmethod
    def _u64_to_sql(value: int) -> int:
        value = int(value) & 0xFFFFFFFFFFFFFFFF
        return value - 0x10000000000000000 if value >= 0x8000000000000000 else value

    @staticmethod
    def _sql_to_u64(value) -> int:
        return int(value or 0) & 0xFFFFFFFFFFFFFFFF

    def ranking_put_score(self, pid: int, unique_id: int, category: int, score: int, misc: int = 0):
        now = self._now()
        uid = self._u64_to_sql(unique_id)
        misc_sql = self._u64_to_sql(misc)
        score = int(int(score) & 0xFFFFFFFF)
        with self.lock:
            row = self.db.execute(
                "SELECT score FROM ranking_scores WHERE category=? AND unique_id=? AND pid=?",
                (int(category), uid, int(pid)),
            ).fetchone()
            if row is None:
                self.db.execute(
                    "INSERT INTO ranking_scores(category, unique_id, pid, score, misc, updated_at) "
                    "VALUES(?, ?, ?, ?, ?, ?)",
                    (int(category), uid, int(pid), score, misc_sql, now),
                )
            else:
                old_score = int(row["score"])
                if score > old_score:
                    self.db.execute(
                        "UPDATE ranking_scores SET score=?, misc=?, updated_at=? "
                        "WHERE category=? AND unique_id=? AND pid=?",
                        (score, misc_sql, now, int(category), uid, int(pid)),
                    )
                elif score == old_score:
                    # Keep the same best score but refresh metadata (and timestamp for deterministic ordering).
                    self.db.execute(
                        "UPDATE ranking_scores SET misc=?, updated_at=? "
                        "WHERE category=? AND unique_id=? AND pid=?",
                        (misc_sql, now, int(category), uid, int(pid)),
                    )
            self.db.commit()

    def ranking_import_dcode(self, pid: int, blob: bytes):
        """Import the records carried by P4AU's uploaded D-Code (DataStore object "dcode").

        The 26624-byte network profile starts with a 64-byte header followed by fixed 320-byte record blocks.
        Block 0 starts at 0x40 with 20 floor counters for Golden Arena courses; a pristine profile has floor 1
        everywhere.  The game does not send Ranking2::PutScore for Golden Arena, it uploads this blob instead.
        Returns the categories that were updated.
        """
        blob = bytes(blob or b"")
        if len(blob) < 0x54:
            return {}
        floors = blob[0x40:0x54]
        floor = max(floors) if floors else 0
        if floor <= 1:
            return {}
        self.ranking_put_score(int(pid), 0, 53, int(floor), 0)
        return {53: int(floor)}

    def ranking_get_scores(self, category: int, unique_id: int = 0, pids=None, limit: int = 100):
        uid = self._u64_to_sql(unique_id)
        args = [int(category), uid]
        sql = (
            "SELECT s.category, s.unique_id, s.pid, s.score, s.misc, s.updated_at, "
            "COALESCE(c.username, c0.username, a.nickname, CAST(s.pid AS TEXT)) AS username, "
            "COALESCE(c.mii, c0.mii, x'') AS mii, "
            "COALESCE(c.binary_data, c0.binary_data, x'') AS binary_data "
            "FROM ranking_scores s "
            "LEFT JOIN ranking_common c ON c.pid=s.pid AND c.unique_id=s.unique_id "
            "LEFT JOIN ranking_common c0 ON c0.pid=s.pid AND c0.unique_id=0 "
            "LEFT JOIN accounts a ON a.pid=s.pid "
            "WHERE s.category=? AND s.unique_id=?"
        )
        if pids is not None:
            pids = [int(p) for p in pids]
            if not pids:
                return []
            sql += " AND s.pid IN (%s)" % ",".join("?" for _ in pids)
            args.extend(pids)
        sql += " ORDER BY s.score DESC, s.updated_at ASC, s.pid ASC LIMIT ?"
        args.append(int(limit))
        rows = []
        for r in self._all(sql, args):
            d = dict(r)
            d["unique_id"] = self._sql_to_u64(d.get("unique_id"))
            d["misc"] = self._sql_to_u64(d.get("misc"))
            rows.append(d)
        return rows

    def ranking_all_scores(self, limit: int = 500):
        rows = self._all(
            "SELECT s.category, s.unique_id, s.pid, s.score, s.misc, s.updated_at, "
            "COALESCE(c.username, c0.username, a.nickname, CAST(s.pid AS TEXT)) AS username "
            "FROM ranking_scores s "
            "LEFT JOIN ranking_common c ON c.pid=s.pid AND c.unique_id=s.unique_id "
            "LEFT JOIN ranking_common c0 ON c0.pid=s.pid AND c0.unique_id=0 "
            "LEFT JOIN accounts a ON a.pid=s.pid "
            "ORDER BY s.category, s.score DESC, s.updated_at ASC LIMIT ?",
            (int(limit),),
        )
        out = []
        for r in rows:
            d = dict(r)
            d["unique_id"] = self._sql_to_u64(d.get("unique_id"))
            d["misc"] = self._sql_to_u64(d.get("misc"))
            out.append(d)
        return out

    def referee_all_stats(self, limit: int = 500):
        rows = self._all(
            "SELECT r.*, COALESCE(a.nickname, CAST(r.pid AS TEXT)) AS nickname "
            "FROM referee_stats r LEFT JOIN accounts a ON a.pid=r.pid "
            "ORDER BY r.rating_value DESC, r.total_win DESC LIMIT ?",
            (int(limit),),
        )
        return [dict(r) for r in rows]

    def ranking_common(self, pid: int, unique_id: int = 0):
        uid = self._u64_to_sql(unique_id)
        row = self._one(
            "SELECT COALESCE(c.username, c0.username, a.nickname, 'player') AS username, "
            "COALESCE(c.mii, c0.mii, x'') AS mii, "
            "COALESCE(c.binary_data, c0.binary_data, x'') AS binary_data "
            "FROM (SELECT ? AS pid, ? AS unique_id) q "
            "LEFT JOIN ranking_common c ON c.pid=q.pid AND c.unique_id=q.unique_id "
            "LEFT JOIN ranking_common c0 ON c0.pid=q.pid AND c0.unique_id=0 "
            "LEFT JOIN accounts a ON a.pid=q.pid",
            (int(pid), uid),
        )
        return dict(row) if row else {"username": "player", "mii": b"", "binary_data": b""}

    def ranking_set_common(self, pid: int, unique_id: int, username: str, mii: bytes, binary_data: bytes):
        now = self._now()
        uid = self._u64_to_sql(unique_id)
        with self.lock:
            self.db.execute(
                "INSERT INTO ranking_common(pid, unique_id, username, mii, binary_data, updated_at) "
                "VALUES(?, ?, ?, ?, ?, ?) ON CONFLICT(pid, unique_id) DO UPDATE SET "
                "username=excluded.username, mii=excluded.mii, binary_data=excluded.binary_data, "
                "updated_at=excluded.updated_at",
                (int(pid), uid, str(username)[:64], sqlite3.Binary(mii or b""),
                 sqlite3.Binary(binary_data or b""), now),
            )
            self.db.commit()

    def ranking_delete_common(self, pid: int, unique_id: int):
        uid = self._u64_to_sql(unique_id)
        self._exec("DELETE FROM ranking_common WHERE pid=? AND unique_id=?", (int(pid), uid))

    # ---- MatchmakeReferee -----------------------------------------------------------------------------------------
    def _stats_fields(self):
        return (
            "unique_id", "category", "pid", "recent_disconnection", "recent_violation", "recent_mismatch",
            "recent_win", "recent_loss", "recent_draw", "total_disconnect", "total_violation",
            "total_mismatch", "total_win", "total_loss", "total_draw", "rating_value",
        )

    def _ensure_stats(self, pid: int, category: int, initial_rating: int = 1500):
        now = self._now()
        category = int(category)
        pid = int(pid)
        with self.lock:
            row = self.db.execute(
                "SELECT * FROM referee_stats WHERE pid=? AND category=?", (pid, category)
            ).fetchone()
            if row is not None:
                return dict(row)
            self.db.execute(
                "INSERT INTO referee_stats(pid, category, unique_id, rating_value, updated_at) VALUES(?, ?, 0, ?, ?)",
                (pid, category, int(initial_rating or 1500), now),
            )
            self.db.commit()
            row = self.db.execute(
                "SELECT * FROM referee_stats WHERE pid=? AND category=?", (pid, category)
            ).fetchone()
            return dict(row) if row else {"unique_id": 0, "category": category, "pid": pid,
                                           "recent_disconnection": 0, "recent_violation": 0,
                                           "recent_mismatch": 0, "recent_win": 0, "recent_loss": 0,
                                           "recent_draw": 0, "total_disconnect": 0, "total_violation": 0,
                                           "total_mismatch": 0, "total_win": 0, "total_loss": 0,
                                           "total_draw": 0, "rating_value": int(initial_rating or 1500)}

    def referee_get_stats(self, pid: int, category: int, initial_rating: int = 1500):
        return self._ensure_stats(pid, category, initial_rating)

    def referee_get_stats_all(self, pid: int):
        rows = self._all("SELECT * FROM referee_stats WHERE pid=? ORDER BY category", (int(pid),))
        return [dict(r) for r in rows]

    def referee_reset_stats(self, pid: int):
        self._exec("DELETE FROM referee_stats WHERE pid=?", (int(pid),))

    def referee_start_round(self, gid: int, category: int, pids, owner_pid: int = 0):
        now = self._now()
        pids = [int(p) for p in pids or []]
        if not pids and owner_pid:
            pids = [int(owner_pid)]
        with self.lock:
            cur = self.db.execute(
                "INSERT INTO referee_rounds(gid, category, state, pids, results, created_at) "
                "VALUES(?, ?, 0, ?, '[]', ?)",
                (int(gid), int(category), json.dumps(pids), now),
            )
            round_id = int(cur.lastrowid)
            self.db.commit()
        return round_id

    def referee_get_round(self, round_id: int):
        row = self._one("SELECT * FROM referee_rounds WHERE id=?", (int(round_id),))
        if not row:
            return None
        out = dict(row)
        try:
            out["pids"] = json.loads(out.get("pids") or "[]")
        except Exception:
            out["pids"] = []
        try:
            out["results"] = json.loads(out.get("results") or "[]")
        except Exception:
            out["results"] = []
        return out

    def referee_round_participants(self, round_id: int):
        rnd = self.referee_get_round(round_id)
        return list(rnd["pids"]) if rnd else []

    def referee_not_summarized(self, pid: int):
        rows = self._all("SELECT * FROM referee_rounds WHERE state=0 ORDER BY id LIMIT 100")
        out = []
        for row in rows:
            r = dict(row)
            try:
                pids = json.loads(r.get("pids") or "[]")
            except Exception:
                pids = []
            try:
                r["results"] = json.loads(r.get("results") or "[]")
            except Exception:
                r["results"] = []
            r["pids"] = pids
            if int(pid) in pids:
                out.append(r)
        return out

    def referee_end_round(self, round_id: int, results, summarized: bool = True):
        now = self._now()
        rnd = self.referee_get_round(round_id)
        if rnd is None:
            return False
        clean_results = []
        for res in results or []:
            clean_results.append({
                "pid": int(getattr(res, "pid", 0) or 0),
                "personal_round_result_flag": int(getattr(res, "personal_round_result_flag", 0) or 0),
                "round_win_loss": int(getattr(res, "round_win_loss", 0) or 0),
                "rating_change": int(getattr(res, "rating_change", 0) or 0),
                "buffer": bytes(getattr(res, "buffer", b"") or b"").hex(),
            })
        with self.lock:
            self.db.execute(
                "UPDATE referee_rounds SET state=?, results=?, ended_at=? WHERE id=?",
                (1 if summarized else 0, json.dumps(clean_results), now, int(round_id)),
            )
            for res in clean_results:
                pid = res["pid"]
                category = int(rnd["category"])
                stats = self._ensure_stats(pid, category)
                win_loss = int(res["round_win_loss"]) & 0xFFFFFFFF
                # NEX referee convention: 0=win, 1=loss, 2=draw. Other values count as mismatch.
                total_win = int(stats["total_win"])
                total_loss = int(stats["total_loss"])
                total_draw = int(stats["total_draw"])
                total_mismatch = int(stats["total_mismatch"])
                if win_loss == 0:
                    total_win += 1
                elif win_loss == 1:
                    total_loss += 1
                elif win_loss == 2:
                    total_draw += 1
                else:
                    total_mismatch += 1
                rating = max(0, int(stats["rating_value"]) + int(res["rating_change"]))
                self.db.execute(
                    "UPDATE referee_stats SET recent_win=?, recent_loss=?, recent_draw=?, "
                    "total_win=?, total_loss=?, total_draw=?, total_mismatch=?, rating_value=?, "
                    "updated_at=? WHERE pid=? AND category=?",
                    (total_win, total_loss, total_draw, total_win, total_loss, total_draw,
                     total_mismatch, rating, now, int(pid), category),
                )
            self.db.commit()
        return True

    def referee_matches(self, limit: int = 100):
        rows = self._all("SELECT * FROM referee_rounds WHERE state=1 ORDER BY ended_at DESC LIMIT ?", (int(limit),))
        out = []
        for row in rows:
            r = dict(row)
            try:
                r["pids"] = json.loads(r.get("pids") or "[]")
            except Exception:
                r["pids"] = []
            try:
                r["results"] = json.loads(r.get("results") or "[]")
            except Exception:
                r["results"] = []
            out.append(r)
        return out

    # ---- admin audit ----------------------------------------------------------------------------------------------
    def audit(self, actor: str, action: str, target: str = "", details: str = ""):
        self._exec(
            "INSERT INTO admin_audit(ts, actor, action, target, details) VALUES(?, ?, ?, ?, ?)",
            (self._now(), str(actor or "admin"), str(action), str(target), str(details)),
        )

    def list_audit(self, limit: int = 200, search: str = ""):
        rows = self._all("SELECT * FROM admin_audit ORDER BY id DESC LIMIT ?", (int(limit) * 3 if search else int(limit),))
        out = [dict(r) for r in rows]
        if search:
            needle = search.lower()
            out = [r for r in out if needle in " ".join(str(r.get(k, "")) for k in ("actor", "action", "target", "details")).lower()]
        return out[: int(limit)]


if __name__ == "__main__":
    import argparse

    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--db", default="private/p4au/dedicated.db")
    ap.add_argument("--stats", action="store_true")
    args = ap.parse_args()
    store = Store(args.db)
    if args.stats:
        print({"accounts": len(store.list_accounts()), "datastore": store.datastore_stats(),
               "bans": len(store.list_bans()), "audit": len(store.list_audit(1000))})
    store.close()
