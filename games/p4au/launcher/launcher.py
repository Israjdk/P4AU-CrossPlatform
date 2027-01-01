#!/usr/bin/env python3
"""P4AU graphical launcher for Linux/PC — runs with plain python3 (no compilation needed).

Uses the desktop's native file picker and dialogs (zenity / kdialog / yad, with a terminal fallback), asks for sudo
only when system build dependencies have to be installed, and guides the user through:
  * installing the game from only the ROM (.nsp/.xci) and prod.keys (title.keys = prod.keys by default)
  * compiling / reinstalling the game
  * playing with the private server settings and optional account
  * testing the NEX/NNCS connection, opening the dedicated-server panel and editing server/user settings

Config is saved in private/p4au/launcher.json (only the server session token by default; the account
password is stored locally only when the player enables "recordar usuario y contraseña").
"""
from __future__ import annotations

import getpass
import hashlib
import io
import json
import os
import secrets
import shlex
import shutil
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
import webbrowser
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
DATA_ROOT = Path(os.environ.get("NX_DATA_ROOT") or (ROOT / "private" / "p4au"))
CONFIG_PATH = DATA_ROOT / "launcher.json"
LOG_PATH = DATA_ROOT / "launcher_install.log"
SETUP_SCRIPT = ROOT / "tools" / "setup_linux.sh"
PREPARE_SCRIPT = ROOT / "games" / "p4au" / "tools" / "prepare_pc.sh"
BUILD_SCRIPT = ROOT / "games" / "p4au" / "tools" / "build_pc.sh"
GAME_EXE = DATA_ROOT / "build" / "p4au"

DEFAULT_SERVER = "189.49.111.202:8080"
DEFAULT_NNCS1 = "189.49.111.202:10025"
DEFAULT_NNCS2 = "189.49.111.202:10025"

APP_VERSION = "1.3.5"
GITHUB_REPO = "Israjdk/P4AU-CrossPlatform"
GITHUB_LATEST_API = f"https://api.github.com/repos/{GITHUB_REPO}/releases/latest"


def version_tuple(value):
    text = str(value or "").strip().lower().lstrip("v")
    text = text.split("-", 1)[0]
    out = []
    for part in text.split("."):
        try:
            out.append(int(part))
        except ValueError:
            out.append(0)
    while len(out) < 4:
        out.append(0)
    return tuple(out[:4])


def is_newer_version(latest, current=APP_VERSION):
    return version_tuple(latest) > version_tuple(current)


def github_latest_release(timeout=8):
    """Latest published GitHub release (or None when offline); P4AU_GITHUB_API overrides the URL for tests."""
    url = os.environ.get("P4AU_GITHUB_API") or GITHUB_LATEST_API
    req = urllib.request.Request(url, headers={
        "User-Agent": f"P4AU-Launcher/{APP_VERSION}",
        "Accept": "application/vnd.github+json",
    })
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            data = json.loads(resp.read().decode("utf-8", "replace"))
    except Exception:
        return None
    if not isinstance(data, dict) or not data.get("tag_name"):
        return None
    assets = []
    for item in data.get("assets") or []:
        if isinstance(item, dict) and item.get("browser_download_url"):
            assets.append({"name": str(item.get("name") or ""), "url": str(item["browser_download_url"])})
    return {
        "tag": str(data.get("tag_name") or ""),
        "name": str(data.get("name") or ""),
        "body": str(data.get("body") or ""),
        "assets": assets,
    }


def select_update_asset(release):
    assets = release.get("assets") if isinstance(release, dict) else None
    candidates = []
    for asset in assets or []:
        name = str(asset.get("name") or "")
        low = name.lower()
        if low.startswith("p4au-linux") and low.endswith(".zip"):
            candidates.append(asset)
    if not candidates:
        for asset in assets or []:
            name = str(asset.get("name") or "").lower()
            if "linux" in name and name.endswith(".zip"):
                candidates.append(asset)
    return candidates[0] if candidates else None


def download_file(url, dest, timeout=120):
    dest = Path(dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    req = urllib.request.Request(url, headers={"User-Agent": f"P4AU-Launcher/{APP_VERSION}"})
    with urllib.request.urlopen(req, timeout=timeout) as resp, dest.open("wb") as out:
        shutil.copyfileobj(resp, out, length=1024 * 1024)
    return dest


def extract_update_zip(zip_path, root):
    """Extract a release zip over the installation root without touching private/p4au user data."""
    root = Path(root).resolve()
    count = 0
    with zipfile.ZipFile(zip_path) as zf:
        for info in zf.infolist():
            name = info.filename.replace("\\", "/")
            if name.endswith("/"):
                continue
            parts = [p for p in name.split("/") if p not in ("", ".")]
            if not parts or ".." in parts:
                continue
            norm = "/".join(parts)
            if norm.startswith(("private/p4au/", ".git/")):
                continue
            target = (root / norm).resolve()
            if root != target and root not in target.parents:
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            with zf.open(info) as src, target.open("wb") as dst:
                shutil.copyfileobj(src, dst, length=1024 * 1024)
            mode = (info.external_attr >> 16) & 0o777
            if mode & 0o111:
                try:
                    os.chmod(target, mode | 0o600)
                except OSError:
                    pass
            count += 1
    return count


def check_for_update(ui, announce_none=False):
    if os.environ.get("P4AU_NO_UPDATE_CHECK") == "1":
        return False
    release = github_latest_release()
    if not release:
        if announce_none:
            ui.warn("Actualización", "No se pudo consultar GitHub. Comprueba tu conexión.")
        return False
    if not is_newer_version(release.get("tag"), APP_VERSION):
        if announce_none:
            ui.info("Actualización", f"Ya tienes la última versión ({APP_VERSION}).")
        return False
    asset = select_update_asset(release)
    if not asset:
        if announce_none:
            ui.warn("Actualización", "La release no incluye paquete para Linux.")
        return False
    tag = release.get("tag") or ""
    if not ui.question("Actualización disponible",
                       f"Hay una nueva versión de P4AU ({tag}).\nActualmente tienes {APP_VERSION}.\n\n"
                       "¿Descargar e instalar la actualización ahora?"):
        return False
    try:
        work = data_root() / "update"
        work.mkdir(parents=True, exist_ok=True)
        zip_path = download_file(asset["url"], work / asset["name"])
        extract_update_zip(zip_path, ROOT)
        try:
            zip_path.unlink()
        except OSError:
            pass
    except Exception as e:
        ui.error("Actualización", f"No se pudo actualizar:\n{e}")
        return False
    ui.info("Actualización instalada", f"P4AU se actualizó a {tag}. El launcher se reiniciará ahora.")
    os.execv(sys.executable, [sys.executable, str(Path(__file__).resolve()), *sys.argv[1:]])
    return True

DEFAULT_CONFIG = {
    "server": DEFAULT_SERVER,
    "nncs1": DEFAULT_NNCS1,
    "nncs2": DEFAULT_NNCS2,
    "user_index": 0,
    "account": {},
    "local_pid": "",
    "last_motd": "",
    "last_rom": "",
    "last_update": "",
    "last_keys": "",
    # Graphics settings (same idea as the Android launcher's performance mode). Defaults keep the original
    # PC quality: scene scale 1.0, high quality, FPS counter on, windowed.
    "scene_scale": "1.0",
    "graphics": "high",
    "show_fps": True,
    "fullscreen": False,
    "opt_mode": False,
    "ost_enabled": False,
    # Discord Rich Presence (local Discord desktop app over IPC). The public Application ID is not a secret.
    "discord_presence": True,
    "discord_app_id": "1588161717844709531",
    "discord_large_image": "",
}

GENERIC_PID_PREFIX = 0x4000000000000000  # 2^62; PID stays positive (< 2^63) and far from account/legacy ranges
USER_UID_HI = 0x4E58485553455231        # "NXHUSER1", the Switch account::Uid high word used by runtime/src/users.cpp
MAX_LOCAL_USERS = 8


def new_local_pid():
    """62 random bits + fixed prefix: collision probability ~1 in 4.6e18 between players."""
    return str(GENERIC_PID_PREFIX | secrets.randbits(62))


def ensure_local_pid(cfg, force=False):
    current = str(cfg.get("local_pid") or "").strip()
    if not force and current.isdigit() and int(current) > 0:
        cfg["local_pid"] = current
        return current
    pid = new_local_pid()
    cfg["local_pid"] = pid
    return pid


def data_root():
    DATA_ROOT.mkdir(parents=True, exist_ok=True)
    return DATA_ROOT


def load_config():
    cfg = dict(DEFAULT_CONFIG)
    try:
        if CONFIG_PATH.is_file():
            data = json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                for key in DEFAULT_CONFIG:
                    if key in data:
                        cfg[key] = data[key]
    except Exception:
        pass
    if not isinstance(cfg.get("account"), dict):
        cfg["account"] = {}
    cfg["scene_scale"] = cfg.get("scene_scale") if cfg.get("scene_scale") in ("0.75", "0.5") else "1.0"
    quality = str(cfg.get("graphics") or "high").strip().lower()
    cfg["graphics"] = quality if quality in ("medium", "low") else "high"
    cfg["show_fps"] = bool(cfg.get("show_fps", True))
    cfg["fullscreen"] = bool(cfg.get("fullscreen", False))
    cfg["opt_mode"] = bool(cfg.get("opt_mode", False))
    cfg["ost_enabled"] = bool(cfg.get("ost_enabled", False))
    for key in ("rb_relay", "rb_room", "rb_local_pad", "red_rollback"):
        cfg.pop(key, None)
    old_pid = cfg.get("local_pid")
    ensure_local_pid(cfg)
    if cfg.get("local_pid") != old_pid:
        save_config(cfg)
    return cfg


def save_config(cfg):
    try:
        data_root()
        tmp = CONFIG_PATH.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(cfg, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        os.chmod(tmp, 0o600)
        tmp.replace(CONFIG_PATH)
        return True
    except Exception:
        return False


def read_user_records():
    """Valid lines of users.txt (<32 hex uid> <nickname>), matching runtime/src/users.cpp."""
    records = []
    path = data_root() / "users.txt"
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return records
    for line in text.splitlines():
        if len(line) < 33 or line[32] != " ":
            continue
        uid = line[:32]
        try:
            hi = int(uid[:16], 16)
            lo = int(uid[16:32], 16)
        except ValueError:
            continue
        if not (hi or lo):
            continue
        nick = line[33:]
        raw = nick.encode("utf-8")[:31]
        nick = raw.decode("utf-8", errors="ignore")
        if not nick:
            continue
        records.append({"hi": hi, "lo": lo, "nickname": nick})
        if len(records) >= MAX_LOCAL_USERS:
            break
    return records


def write_user_records(records):
    path = data_root() / "users.txt"
    tmp = path.with_suffix(".txt.tmp")
    with tmp.open("w", encoding="utf-8", newline="\n") as f:
        for rec in records:
            f.write(f"{rec['hi']:016x}{rec['lo']:016x} {rec['nickname']}\n")
    try:
        os.chmod(tmp, 0o600)
    except OSError:
        pass
    tmp.replace(path)


def read_users():
    return [r["nickname"] for r in read_user_records()]


def clean_user_name(name):
    name = str(name or "").strip()
    if not name:
        raise ValueError("El nombre de usuario no puede estar vacio.")
    if any(ord(ch) < 32 or ord(ch) == 127 for ch in name):
        raise ValueError("El nombre contiene caracteres no validos.")
    if len(name.encode("utf-8")) > 31:
        raise ValueError("El nombre es demasiado largo (maximo 31 caracteres).")
    return name


def user_save_folder(rec):
    uid = f"{rec['hi']:016x}{rec['lo']:016x}"
    if rec["lo"] == 1 and rec["hi"] == USER_UID_HI:
        return "save"
    return "save_" + uid


def add_local_user(name):
    records = read_user_records()
    name = clean_user_name(name)
    if len(records) >= MAX_LOCAL_USERS:
        raise ValueError("Ya hay 8 usuarios locales (maximo de la consola).")
    if any(r["nickname"].casefold() == name.casefold() for r in records):
        raise ValueError("Ya existe un usuario local con ese nombre.")
    if records:
        hi = records[0]["hi"] or USER_UID_HI
        lo = max(int(r["lo"]) for r in records) + 1
    else:
        hi, lo = USER_UID_HI, 1
    if lo >= (1 << 64):
        raise ValueError("No quedan identificadores de usuario disponibles.")
    records.append({"hi": hi, "lo": lo, "nickname": name})
    write_user_records(records)
    return records


def delete_local_user(index):
    records = read_user_records()
    if index < 0 or index >= len(records):
        raise ValueError("Usuario local no valido.")
    removed = records.pop(index)
    write_user_records(records)
    try:
        base = (data_root() / "user").resolve()
        target = (base / user_save_folder(removed)).resolve()
        if target.parent == base and target.is_dir():
            shutil.rmtree(target, ignore_errors=True)
    except OSError:
        pass
    return records


def selected_user(users, cfg):
    if not users:
        return 0, "Por defecto"
    try:
        idx = int(cfg.get("user_index", 0)) % len(users)
    except (TypeError, ValueError):
        idx = 0
    return idx, users[idx]


def has_display():
    return bool(os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"))


def _which(name):
    return shutil.which(name)


class UI:
    """Thin wrapper around zenity/kdialog/yad with a terminal fallback."""

    def __init__(self):
        self.headless = not has_display()
        desktop = (os.environ.get("XDG_CURRENT_DESKTOP") or "").lower()
        self.kind = None
        if not self.headless:
            if "kde" in desktop and _which("kdialog"):
                self.kind = "kdialog"
            elif _which("zenity"):
                self.kind = "zenity"
            elif _which("kdialog"):
                self.kind = "kdialog"
            elif _which("yad"):
                self.kind = "yad"
        self.zenity = _which("zenity") if not self.headless else None

    def _run(self, args, timeout=180):
        try:
            r = subprocess.run(args, text=True, capture_output=True, timeout=timeout)
            return r.returncode, r.stdout.strip(), r.stderr.strip()
        except Exception as e:
            return 1, "", str(e)

    def _msg(self, kind, title, text):
        text = str(text)
        if self.kind == "zenity":
            flag = {"info": "--info", "warn": "--warning", "error": "--error"}.get(kind, "--info")
            self._run(["zenity", flag, f"--title={title}", f"--text={text}", "--width=560"])
        elif self.kind == "kdialog":
            flag = {"info": "--msgbox", "warn": "--sorry", "error": "--error"}.get(kind, "--msgbox")
            self._run(["kdialog", "--title", title, flag, text])
        elif self.kind == "yad":
            flag = {"info": "--info", "warn": "--warning", "error": "--error"}.get(kind, "--info")
            self._run(["yad", flag, f"--title={title}", f"--text={text}", "--width=560"])
        else:
            prefix = {"info": "", "warn": "AVISO: ", "error": "ERROR: "}.get(kind, "")
            print(f"\n[{title}] {prefix}{text}\n", flush=True)

    def info(self, title, text):
        self._msg("info", title, text)

    def warn(self, title, text):
        self._msg("warn", title, text)

    def error(self, title, text):
        self._msg("error", title, text)

    def question(self, title, text):
        if self.kind == "zenity":
            code, _, _ = self._run(["zenity", "--question", f"--title={title}", f"--text={text}", "--width=560"])
            return code == 0
        if self.kind == "kdialog":
            code, _, _ = self._run(["kdialog", "--title", title, "--yesno", text])
            return code == 0
        if self.kind == "yad":
            code, _, _ = self._run(["yad", "--question", f"--title={title}", f"--text={text}"])
            return code == 0
        ans = input(f"\n[{title}] {text} [s/N]: ").strip().lower()
        return ans in ("s", "si", "sí", "y", "yes")

    def entry(self, title, text, initial=""):
        if self.kind == "zenity":
            code, out, _ = self._run(["zenity", "--entry", f"--title={title}", f"--text={text}",
                                      f"--entry-text={initial}", "--width=520"])
            return out if code == 0 else None
        if self.kind == "kdialog":
            code, out, _ = self._run(["kdialog", "--title", title, "--inputbox", text, str(initial)])
            return out if code == 0 else None
        if self.kind == "yad":
            code, out, _ = self._run(["yad", "--entry", f"--title={title}", f"--text={text}",
                                      f"--entry-text={initial}", "--width=520"])
            return out if code == 0 else None
        try:
            val = input(f"\n{text} [{initial}]: ").strip()
            return val or initial
        except EOFError:
            return None

    def password(self, title, text):
        if self.kind == "zenity":
            code, out, _ = self._run(["zenity", "--password", f"--title={title}", f"--text={text}"])
            return out if code == 0 else None
        if self.kind == "kdialog":
            code, out, _ = self._run(["kdialog", "--title", title, "--password", text])
            return out if code == 0 else None
        if self.kind == "yad":
            code, out, _ = self._run(["yad", "--entry", "--hide-text", f"--title={title}", f"--text={text}"])
            return out if code == 0 else None
        try:
            return getpass.getpass(f"\n{text}: ")
        except (EOFError, KeyboardInterrupt):
            return None

    def choose(self, title, text, options, width=680, height=430):
        """options: list of (label, value); returns value or None if cancelled."""
        if not options:
            return None
        if self.kind == "zenity":
            cmd = ["zenity", "--list", "--radiolist", f"--title={title}", f"--text={text}",
                   f"--width={width}", f"--height={height}", "--column=", "--column=Opción",
                   "--hide-column=1", "--print-column=2"]
            for i, (label, _value) in enumerate(options):
                cmd += ["TRUE" if i == 0 else "FALSE", label]
            code, out, _ = self._run(cmd)
            if code != 0:
                return None
            for label, value in options:
                if label == out:
                    return value
            return None
        if self.kind == "kdialog":
            cmd = ["kdialog", "--title", title, "--menu", text]
            for label, value in options:
                cmd += [str(value), label]
            code, out, _ = self._run(cmd)
            if code != 0:
                return None
            for label, value in options:
                if str(value) == out:
                    return value
            return None
        if self.kind == "yad":
            cmd = ["yad", "--list", "--radiolist", f"--title={title}", f"--text={text}",
                   f"--width={width}", f"--height={height}", "--column=", "--column=Opción",
                   "--hide-column=1", "--print-column=2"]
            for i, (label, _value) in enumerate(options):
                cmd += ["TRUE" if i == 0 else "FALSE", label]
            code, out, _ = self._run(cmd)
            if code != 0:
                return None
            for label, value in options:
                if label == out:
                    return value
            return None
        print(f"\n=== {title} ===")
        if text:
            print(text)
        for i, (label, _value) in enumerate(options, 1):
            print(f"  {i}) {label}")
        try:
            raw = input("Elige una opción: ").strip()
        except EOFError:
            return None
        if raw.isdigit() and 1 <= int(raw) <= len(options):
            return options[int(raw) - 1][1]
        for label, value in options:
            if raw.lower() == label.lower():
                return value
        return None

    def pick_file(self, title, filters, start_dir=None):
        start = Path(start_dir).expanduser() if start_dir else Path.home() / "Downloads"
        if not start.is_dir():
            start = Path.home()
        if self.kind == "zenity":
            cmd = ["zenity", "--file-selection", f"--title={title}", f"--filename={start}/"]
            for name, patterns in filters:
                cmd.append(f"--file-filter={name} | {patterns}")
        elif self.kind == "kdialog":
            cmd = ["kdialog", "--title", title, "--getopenfilename", str(start)]
            if filters:
                cmd.append(f"{filters[0][1]}|{filters[0][0]}")
        elif self.kind == "yad":
            cmd = ["yad", "--file", f"--title={title}", f"--filename={start}/", "--mode=open"]
            for name, patterns in filters:
                cmd.append(f"--file-filter={name} | {patterns}")
        else:
            print(f"\n{title}")
            try:
                val = input(f"Ruta del archivo (Enter para cancelar): ").strip()
            except EOFError:
                return None
            if not val:
                return None
            p = Path(val).expanduser()
            return str(p) if p.is_file() else None
        code, out, err = self._run(cmd, timeout=3600)
        if code != 0:
            return None
        out = out.strip()
        return out or None

    def show_log(self):
        if not LOG_PATH.is_file():
            self.info("Registro", "Todavía no hay registro.")
            return
        if self.kind == "zenity":
            self._run(["zenity", "--text-info", "--title=Registro de instalación",
                       f"--filename={LOG_PATH}", "--width=920", "--height=620"])
        elif self.kind == "kdialog":
            self._run(["kdialog", "--title", "Registro de instalación", "--textbox", str(LOG_PATH)])
        elif self.kind == "yad":
            self._run(["yad", "--text-info", "--title=Registro de instalación", f"--filename={LOG_PATH}",
                       "--width=920", "--height=620"])
        else:
            print(LOG_PATH.read_text(encoding="utf-8", errors="replace")[-8000:])


def log_line(line):
    try:
        data_root()
        with LOG_PATH.open("a", encoding="utf-8") as f:
            f.write(line + "\n")
    except OSError:
        pass


def run_capture(cmd, timeout=30):
    try:
        r = subprocess.run(cmd, cwd=str(ROOT), text=True, capture_output=True, timeout=timeout)
        return r.returncode, (r.stdout or "") + (r.stderr or "")
    except Exception as e:
        return 1, str(e)


def _ui_progress_command(ui, title, text):
    if ui.zenity:
        return [ui.zenity, "--progress", "--pulsate", "--auto-close", "--no-cancel",
                f"--title={title}", f"--text={text}", "--width=620"]
    return None


def run_progress(ui, title, text, cmd, privileged=False, password=None):
    """Run a build/setup command with a graphical progress window and a persistent log."""
    log_line(f"\n=== {time.strftime('%Y-%m-%d %H:%M:%S')} {title} ===")
    log_line("$ " + " ".join(shlex.quote(str(c)) for c in cmd))
    env = os.environ.copy()
    env.setdefault("PYTHONUNBUFFERED", "1")
    stdin = subprocess.DEVNULL
    actual = [str(c) for c in cmd]
    if privileged:
        if os.geteuid() == 0:
            pass
        elif password is not None:
            actual = ["sudo", "-S", "-k", "-p", ""] + actual
            stdin = subprocess.PIPE
        elif subprocess.run(["sudo", "-n", "true"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
            actual = ["sudo", "-n"] + actual
        else:
            actual = ["sudo"] + actual
    progress = None
    pcmd = _ui_progress_command(ui, title, text)
    if pcmd:
        try:
            progress = subprocess.Popen(pcmd, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                        stderr=subprocess.DEVNULL, text=True)
        except Exception:
            progress = None
    try:
        proc = subprocess.Popen(actual, cwd=str(ROOT), env=env, stdin=stdin, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, bufsize=1)
    except Exception as e:
        log_line(f"ERROR: {e}")
        if progress:
            try:
                progress.terminate()
            except Exception:
                pass
        ui.error(title, f"No se pudo iniciar el proceso: {e}")
        return 1
    if privileged and password is not None and proc.stdin:
        try:
            proc.stdin.write(password + "\n")
            proc.stdin.flush()
            proc.stdin.close()
        except Exception:
            pass
    tail = []
    try:
        assert proc.stdout is not None
        for line in proc.stdout:
            line = line.rstrip("\n")
            log_line(line)
            tail.append(line)
            if len(tail) > 80:
                tail = tail[-80:]
            if progress and progress.poll() is None:
                try:
                    progress.stdin.write("# " + line[:140] + "\n")
                    progress.stdin.flush()
                except Exception:
                    progress = None
            elif not ui.headless:
                pass
            elif ui.headless:
                print(line, flush=True)
        rc = proc.wait()
    except KeyboardInterrupt:
        try:
            proc.terminate()
        except Exception:
            pass
        rc = 130
    if progress:
        try:
            progress.stdin.close()
        except Exception:
            pass
        try:
            progress.wait(timeout=1.0)
        except Exception:
            try:
                progress.terminate()
            except Exception:
                pass
    if rc != 0:
        log_line(f"### exit code {rc}")
        detail = "\n".join(tail[-8:])
        ui.error(title, f"El proceso falló (código {rc}).\n\n{detail}\n\nRegistro: {LOG_PATH}")
        if ui.question("Ver registro", "¿Quieres abrir el registro completo de la instalación?"):
            ui.show_log()
    return rc


def split_host_port(addr, default_port=8080):
    s = (addr or "").strip().rstrip("/")
    if s.startswith("http://"):
        s = s[7:]
    if s.startswith("["):
        host, _, rest = s[1:].partition("]")
        port = int(rest[1:]) if rest.startswith(":") else default_port
        return host, port
    if s.count(":") == 1:
        host, port_s = s.rsplit(":", 1)
        try:
            return host, int(port_s)
        except ValueError:
            return host, default_port
    return s, default_port


def http_json(server, method, path, payload=None, token="", timeout=5):
    host, port = split_host_port(server)
    url = f"http://{host}:{port}{path}"
    data = json.dumps(payload).encode("utf-8") if payload is not None else None
    headers = {"Accept": "application/json"}
    if data is not None:
        headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8", "replace") or "{}")
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            obj = json.loads(raw or "{}")
        except Exception:
            obj = {"ok": False, "error": raw or str(e)}
        return e.code, obj
    except Exception as e:
        return 0, {"ok": False, "error": str(e)}


def udp_probe(host, port=10025, timeout=0.7):
    try:
        infos = socket.getaddrinfo(host, port, socket.AF_INET, socket.SOCK_DGRAM)
        if not infos:
            return False
        family, socktype, proto, _canon, addr = infos[0]
        sock = socket.socket(family, socktype, proto)
        sock.settimeout(timeout)
        try:
            probe = b"\x00\x00\x00\x65" + b"\x00" * 12
            sock.sendto(probe, addr)
            data, _ = sock.recvfrom(64)
            return len(data) >= 16 and data[:4] == b"\x00\x00\x00\x65"
        finally:
            sock.close()
    except OSError:
        return False


def dependency_status(ui):
    sys_rc, sys_out = run_capture(["bash", str(SETUP_SCRIPT), "--check-system"])
    priv_rc, priv_out = run_capture(["bash", str(SETUP_SCRIPT), "--check-private"])
    return sys_rc == 0, sys_out.strip(), priv_rc == 0, priv_out.strip()


def ensure_build_dependencies(ui):
    sys_ok, sys_out, priv_ok, priv_out = dependency_status(ui)
    if not sys_ok:
        msg = ("Faltan dependencias del sistema para compilar P4AU:\n\n" + (sys_out or "(detalles no disponibles)") +
               "\n\n¿Quieres instalarlas ahora?\nSe pedirá tu contraseña de administrador (sudo) para usar el "
               "gestor de paquetes del sistema.")
        if not ui.question("Instalar dependencias del sistema", msg):
            ui.info("Instalación cancelada", "Sin las dependencias del sistema no se puede compilar el juego.")
            return False
        password = ui.password("Permisos de administrador",
                               "Introduce tu contraseña de administrador (sudo) para instalar las dependencias del "
                               "sistema (clang, cmake, ninja, SDL3, Vulkan, FFmpeg, zenity...).")
        if password is None:
            ui.info("Instalación cancelada", "No se solicitó la contraseña de administrador.")
            return False
        rc = run_progress(ui, "Instalando dependencias del sistema",
                          "Instalando paquetes del sistema con sudo...",
                          ["bash", str(SETUP_SCRIPT), "--system-only"], privileged=True, password=password)
        if rc != 0:
            ui.error("Dependencias", "No se pudieron instalar las dependencias del sistema. "
                                     "Comprueba tu conexión, la contraseña de sudo y el registro.")
            return False
    if not priv_ok:
        rc = run_progress(ui, "Descargando herramientas de compilación",
                          "Preparando Python venv, Vulkan-Headers, libopus, .NET SDK y traductor de shaders...\n"
                          "La primera vez puede tardar varios minutos.",
                          ["bash", str(SETUP_SCRIPT)])
        if rc != 0:
            ui.error("Herramientas", "No se pudieron preparar las herramientas de compilación. "
                                     "Revisa tu conexión a Internet y el registro.")
            return False
    return True


def install_system_dependencies(ui):
    password = ui.password("Permisos de administrador",
                           "Introduce tu contraseña de administrador (sudo) para instalar las dependencias del "
                           "sistema necesarias para compilar P4AU (clang, cmake, ninja, SDL3, Vulkan, FFmpeg, "
                           "zenity...).")
    if password is None:
        ui.info("Dependencias del sistema", "Instalación cancelada.")
        return False
    rc = run_progress(ui, "Instalando dependencias del sistema",
                      "Instalando paquetes del sistema con sudo...",
                      ["bash", str(SETUP_SCRIPT), "--system-only"], privileged=True, password=password)
    if rc != 0:
        ui.error("Dependencias del sistema", "No se pudieron instalar las dependencias del sistema. "
                                             "Comprueba tu conexión, la contraseña de sudo y el registro.")
        return False
    ui.info("Dependencias del sistema", "Dependencias del sistema instaladas correctamente.")
    return True


def install_game(ui, cfg):
    start_dir = None
    last_rom = str(cfg.get("last_rom") or "")
    if last_rom:
        start_dir = str(Path(last_rom).parent)
    rom = ui.pick_file(
        "1/3 · Selecciona la ROM base de Persona 4 Arena Ultimax (.nsp o .xci)",
        [("ROM de Switch (*.nsp, *.xci)", "*.nsp *.xci"), ("Todos los archivos", "*")],
        start_dir,
    )
    if not rom:
        return False
    if not Path(rom).is_file():
        ui.error("ROM", f"No encuentro el archivo:\n{rom}")
        return False
    update_start = str(Path(cfg.get("last_update")).parent) if cfg.get("last_update") else str(Path(rom).parent)
    update = ui.pick_file(
        "2/3 · Selecciona la actualización 1.0.2 de Persona 4 Arena Ultimax (.nsp o .xci)",
        [("Actualización de Switch (*.nsp, *.xci)", "*.nsp *.xci"), ("Todos los archivos", "*")],
        update_start,
    )
    if not update:
        ui.error("Actualización 1.0.2", "La actualización 1.0.2 es obligatoria para instalar P4AU.")
        return False
    if not Path(update).is_file():
        ui.error("Actualización 1.0.2", f"No encuentro el archivo:\n{update}")
        return False
    keys_start = str(Path(cfg.get("last_keys")).parent) if cfg.get("last_keys") else start_dir
    keys = ui.pick_file(
        "3/3 · Selecciona tu archivo prod.keys",
        [("Archivos de claves (*.keys, prod.keys, title.keys)", "*.keys prod.keys title.keys"),
         ("Todos los archivos", "*")],
        keys_start,
    )
    if not keys:
        return False
    if not Path(keys).is_file():
        ui.error("prod.keys", f"No encuentro el archivo:\n{keys}")
        return False
    cfg["last_rom"] = rom
    cfg["last_update"] = update
    cfg["last_keys"] = keys
    save_config(cfg)
    if not ensure_build_dependencies(ui):
        return False
    ui.info("Preparando el juego",
            "Se va a importar la ROM base + la actualización 1.0.2, recompilar el juego y traducir los shaders.\n"
            "Esto usa bastante CPU, disco (~15 GB) y puede tardar varios minutos.\n"
            "La ventana de progreso mostrará el avance.")
    rc = run_progress(ui, "Importando y preparando P4AU",
                      "Paso 1/2: importando la ROM + actualización 1.0.2 y traduciendo shaders (puede tardar varios minutos)...",
                      ["bash", str(PREPARE_SCRIPT), keys, keys, rom, update])
    if rc != 0:
        return False
    rc = run_progress(ui, "Compilando P4AU",
                      "Paso 2/2: compilando el juego...",
                      ["bash", str(BUILD_SCRIPT)])
    if rc != 0:
        return False
    if not GAME_EXE.is_file():
        ui.error("Compilación", f"La compilación terminó pero no encuentro {GAME_EXE}.")
        return False
    ui.info("P4AU instalado", "P4AU está listo. Ya puedes pulsar JUGAR.")
    return True


def compile_game(ui, cfg):
    if not (DATA_ROOT / "gen" / "main").exists():
        if ui.question("Compilar P4AU", "Todavía no está preparado el juego. ¿Quieres instalarlo ahora desde tu ROM "
                                        "y prod.keys?"):
            return install_game(ui, cfg)
        return False
    if not ensure_build_dependencies(ui):
        return False
    rc = run_progress(ui, "Compilando P4AU", "Compilando P4AU...",
                      ["bash", str(BUILD_SCRIPT)])
    if rc == 0 and GAME_EXE.is_file():
        ui.info("Compilación", "Compilación terminada. Ya puedes jugar.")
        return True
    return False


def cloud_save_folder(cfg):
    records = read_user_records()
    if not records:
        return None
    try:
        idx = int(cfg.get("user_index", 0)) % len(records)
    except (TypeError, ValueError):
        idx = 0
    return user_save_folder(records[idx])


def save_content_hash(save_dir):
    if not save_dir.is_dir():
        return ""
    files = sorted((p for p in save_dir.rglob("*") if p.is_file()),
                   key=lambda p: p.relative_to(save_dir).as_posix())
    if not files:
        return ""
    h = hashlib.sha256()
    for p in files:
        rel = p.relative_to(save_dir).as_posix().encode("utf-8")
        data = p.read_bytes()
        h.update(rel + b"\0" + len(data).to_bytes(8, "little") + data)
    return h.hexdigest()


def build_save_zip(save_dir):
    buf = io.BytesIO()
    files = sorted((p for p in save_dir.rglob("*") if p.is_file()),
                   key=lambda p: p.relative_to(save_dir).as_posix())
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
        for p in files:
            rel = p.relative_to(save_dir).as_posix()
            zi = zipfile.ZipInfo(rel, date_time=(1980, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o600 << 16
            z.writestr(zi, p.read_bytes())
    return buf.getvalue()


def extract_save_zip(data, save_dir):
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        names = []
        for info in z.infolist():
            if info.is_dir():
                continue
            path = Path(info.filename)
            if path.is_absolute() or any(part in ("", ".", "..") for part in path.parts):
                raise ValueError("ruta inválida en el guardado")
            names.append((info, path))
        if save_dir.exists():
            shutil.rmtree(save_dir)
        save_dir.mkdir(parents=True, exist_ok=True)
        for info, path in names:
            target = save_dir.joinpath(*path.parts)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(z.read(info))


def cloud_request(server, method, path, token, data=None, timeout=15):
    host, port = split_host_port(server)
    headers = {"Authorization": f"Bearer {token}"}
    if data is not None:
        headers["Content-Type"] = "application/octet-stream"
    req = urllib.request.Request(f"http://{host}:{port}{path}", data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read(), dict(resp.headers)
    except urllib.error.HTTPError as e:
        return e.code, e.read(), {}
    except Exception:
        return 0, b"", {}


def cloud_state_path(pid, folder):
    return DATA_ROOT / "user" / f".cloud_{pid}_{folder}.json"


def cloud_state_load(path):
    try:
        if path.is_file():
            obj = json.loads(path.read_text(encoding="utf-8"))
            if isinstance(obj, dict):
                return obj
    except Exception:
        pass
    return {}


def cloud_state_save(path, state):
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(state), encoding="utf-8")
    except Exception:
        pass


def cloud_upload_save(server, token, data):
    status, raw, _ = cloud_request(server, "POST", "/api/account/save", token, data)
    try:
        obj = json.loads(raw.decode("utf-8", "replace") or "{}")
    except Exception:
        obj = {}
    return status, obj


def cloud_save_sync_before(cfg):
    acct = cfg.get("account") or {}
    token = str(acct.get("token") or "")
    pid = str(acct.get("pid") or "")
    folder = cloud_save_folder(cfg)
    if not token or not pid or not folder:
        return
    server = cfg.get("server") or DEFAULT_SERVER
    save_dir = DATA_ROOT / "user" / folder
    state_path = cloud_state_path(pid, folder)
    state = cloud_state_load(state_path)
    status, meta = http_json(server, "GET", "/api/account/save", token=token, timeout=8)
    if status != 200 or not meta.get("ok"):
        log_line(f"cloud save: no se pudo consultar el servidor (HTTP {status})")
        return
    exists = bool(meta.get("exists"))
    server_sha = str(meta.get("sha256") or "")
    local_hash = save_content_hash(save_dir)
    local_present = bool(local_hash)
    if local_present and local_hash != str(state.get("local_sha") or ""):
        zip_data = build_save_zip(save_dir)
        st2, obj = cloud_upload_save(server, token, zip_data)
        if st2 == 200 and obj.get("ok"):
            cloud_state_save(state_path, {"local_sha": local_hash, "server_sha": str(obj.get("sha256") or "")})
            log_line(f"cloud save: subido guardado local ({len(zip_data)} B)")
        else:
            log_line(f"cloud save: error al subir (HTTP {st2})")
    elif exists and (server_sha != str(state.get("server_sha") or "") or not local_present):
        st2, data, hdr = cloud_request(server, "GET", "/api/account/save/download", token)
        if st2 == 200 and data:
            try:
                extract_save_zip(data, save_dir)
                cloud_state_save(state_path, {
                    "local_sha": save_content_hash(save_dir),
                    "server_sha": server_sha or hdr.get("X-Save-Sha256", ""),
                })
                log_line(f"cloud save: descargado guardado del servidor ({len(data)} B)")
            except Exception as e:
                log_line(f"cloud save: guardado inválido: {e}")
    elif local_present and not exists:
        zip_data = build_save_zip(save_dir)
        st2, obj = cloud_upload_save(server, token, zip_data)
        if st2 == 200 and obj.get("ok"):
            cloud_state_save(state_path, {"local_sha": local_hash, "server_sha": str(obj.get("sha256") or "")})
            log_line(f"cloud save: subido guardado local ({len(zip_data)} B)")


def cloud_save_sync_after(cfg):
    acct = cfg.get("account") or {}
    token = str(acct.get("token") or "")
    pid = str(acct.get("pid") or "")
    folder = cloud_save_folder(cfg)
    if not token or not pid or not folder:
        return
    save_dir = DATA_ROOT / "user" / folder
    local_hash = save_content_hash(save_dir)
    if not local_hash:
        return
    server = cfg.get("server") or DEFAULT_SERVER
    zip_data = build_save_zip(save_dir)
    st, obj = cloud_upload_save(server, token, zip_data)
    if st == 200 and obj.get("ok"):
        cloud_state_save(cloud_state_path(pid, folder), {
            "local_sha": local_hash,
            "server_sha": str(obj.get("sha256") or ""),
        })
        log_line(f"cloud save: progreso subido ({len(zip_data)} B)")
    else:
        log_line(f"cloud save: no se pudo subir el progreso (HTTP {st})")


def _cloud_context(cfg):
    acct = cfg.get("account") or {}
    token = str(acct.get("token") or "")
    pid = str(acct.get("pid") or "")
    if not token or not pid:
        return None, "Inicia sesión en la cuenta del servidor para usar la partida en la nube."
    folder = cloud_save_folder(cfg)
    if not folder:
        return None, "Crea un usuario local primero."
    return (cfg.get("server") or DEFAULT_SERVER, token, pid, folder), ""


def dashboard_friends(cfg, method, data):
    acct = cfg.get("account") or {}
    token = str(acct.get("token") or "")
    if not token:
        return {"ok": False, "error": "Inicia sesión en la cuenta del servidor para usar amigos."}
    server = cfg.get("server") or DEFAULT_SERVER
    body = None
    if method == "POST":
        body = json.dumps(data or {}).encode("utf-8")
    st, raw, _ = cloud_request(server, method, "/api/friends", token, body, timeout=10)
    try:
        obj = json.loads(raw.decode("utf-8", "replace") or "{}")
    except Exception:
        obj = {}
    if st != 200:
        return {"ok": False, "error": str(obj.get("error") or f"HTTP {st}")}
    if not isinstance(obj, dict):
        return {"ok": False, "error": "respuesta inválida del servidor"}
    obj["ok"] = bool(obj.get("ok", True))
    return obj


def dashboard_cloud_status(cfg):
    ctx, err = _cloud_context(cfg)
    if not ctx:
        return {"ok": True, "exists": False, "message": err}
    server, token, pid, folder = ctx
    status, meta = http_json(server, "GET", "/api/account/save", token=token, timeout=8)
    if status != 200 or not meta.get("ok"):
        return {"ok": False, "error": f"No se pudo consultar la nube (HTTP {status})."}
    if not meta.get("exists"):
        return {"ok": True, "exists": False, "message": "Sin partida en la nube todavía."}
    size = int(meta.get("size") or 0)
    updated = float(meta.get("updated_at") or 0)
    when = time.strftime("%d/%m/%Y %H:%M", time.localtime(updated)) if updated else ""
    msg = f"Nube: {size / 1024.0:.1f} KB" + (f" · {when}" if when else "")
    return {"ok": True, "exists": True, "message": msg, "size": size, "updated_at": updated}


def dashboard_cloud_upload(cfg):
    ctx, err = _cloud_context(cfg)
    if not ctx:
        return {"ok": False, "error": err}
    server, token, pid, folder = ctx
    save_dir = DATA_ROOT / "user" / folder
    if not save_content_hash(save_dir):
        return {"ok": False, "error": "No hay partida local guardada para este usuario."}
    zip_data = build_save_zip(save_dir)
    st, obj = cloud_upload_save(server, token, zip_data)
    if st == 200 and obj.get("ok"):
        cloud_state_save(cloud_state_path(pid, folder), {
            "local_sha": save_content_hash(save_dir),
            "server_sha": str(obj.get("sha256") or ""),
        })
        log_line(f"cloud save: subido guardado local manualmente ({len(zip_data)} B)")
        return {"ok": True, "message": "Partida subida a la nube."}
    return {"ok": False, "error": f"No se pudo subir la partida (HTTP {st})."}


def dashboard_cloud_restore(cfg):
    ctx, err = _cloud_context(cfg)
    if not ctx:
        return {"ok": False, "error": err}
    server, token, pid, folder = ctx
    status, meta = http_json(server, "GET", "/api/account/save", token=token, timeout=8)
    if status != 200 or not meta.get("ok"):
        return {"ok": False, "error": f"No se pudo consultar la nube (HTTP {status})."}
    if not meta.get("exists"):
        return {"ok": False, "error": "No hay ninguna partida guardada en la nube."}
    st, data, hdr = cloud_request(server, "GET", "/api/account/save/download", token)
    if st != 200 or not data:
        return {"ok": False, "error": f"No se pudo descargar la partida (HTTP {st})."}
    save_dir = DATA_ROOT / "user" / folder
    try:
        extract_save_zip(data, save_dir)
    except Exception as e:
        return {"ok": False, "error": f"Guardado inválido: {e}"}
    cloud_state_save(cloud_state_path(pid, folder), {
        "local_sha": save_content_hash(save_dir),
        "server_sha": str(meta.get("sha256") or hdr.get("X-Save-Sha256", "")),
    })
    log_line(f"cloud save: restaurado guardado desde la nube ({len(data)} B)")
    return {"ok": True, "message": "Partida restaurada desde la nube."}


def play_game(ui, cfg):
    """Launch P4AU with the normal online RED (rollback netcode is automatic inside its fights)."""
    last_rom = str(cfg.get("last_rom") or "")
    last_update = str(cfg.get("last_update") or "")
    last_keys = str(cfg.get("last_keys") or "")
    inputs_ok = (last_rom and last_update and last_keys and Path(last_rom).is_file()
                 and Path(last_update).is_file() and Path(last_keys).is_file())
    if not GAME_EXE.is_file() or not inputs_ok:
        msg = ("El juego todavía no está instalado. ¿Quieres instalarlo ahora?\n"
               "Necesitas la ROM base, la actualización 1.0.2 y tu archivo prod.keys."
               if not GAME_EXE.is_file() else
               "Falta la ROM base, la actualización 1.0.2 o prod.keys. ¿Quieres volver a prepararlo ahora?")
        if ui.question("Jugar a P4AU", msg):
            if not install_game(ui, cfg):
                return
        else:
            return
    if not GAME_EXE.is_file():
        return
    users = read_users()
    idx, nick = selected_user(users, cfg)
    env = os.environ.copy()
    opt = bool(cfg.get("opt_mode", False))
    scene = "0.5" if opt else (cfg.get("scene_scale") if cfg.get("scene_scale") in ("0.75", "0.5") else "1.0")
    graphics = "low" if opt else (cfg.get("graphics") if cfg.get("graphics") in ("medium", "low") else "high")
    env.update({
        "NX_DATA_ROOT": str(DATA_ROOT),
        "NX_USER": str(idx + 1),
        "NX_MEM_LIMIT_GB": "10",
        "NX_GPU": "discrete",
        "NX_FPS_CAP": "60",
        "NX_HANDHELD": "1",
        "NX_LOG": str(DATA_ROOT / "nx.log"),
        "NX_SCENE_SCALE": scene,
        "NX_PERF_MODE": "0" if scene == "1.0" else "1",
        "NX_LOD_BIAS": "1" if graphics == "low" else "0.5" if graphics == "medium" else "0",
        "NX_SHOW_FPS": "1" if (cfg.get("show_fps", True) and not opt) else "0",
        "NX_OST_ENABLED": "1" if cfg.get("ost_enabled", False) else "0",
        # Rollback RED is disabled in the launchers for now (still experimental): force it off even if the shell
        # has a stale NX_RED_ROLLBACK=1.
        "NX_RED_ROLLBACK": "0",
    })
    if opt:
        env["NX_OPTIMIZED"] = "1"
    else:
        env.pop("NX_OPTIMIZED", None)
    if cfg.get("fullscreen"):
        env["NX_FULLSCREEN"] = "1"
    else:
        env.pop("NX_FULLSCREEN", None)
    # Read the base game + update 1.0.2 directly from the player's NSP/XCI (in place).
    last_rom = str(cfg.get("last_rom") or "")
    last_update = str(cfg.get("last_update") or "")
    last_keys = str(cfg.get("last_keys") or "")
    if last_rom and last_update and last_keys and Path(last_rom).is_file() and Path(last_update).is_file() and Path(last_keys).is_file():
        env["NX_GAME_NSP"] = last_rom
        env["NX_UPDATE_NSP"] = last_update
        env["NX_KEYS"] = last_keys
        env["NX_TITLE_KEYS"] = last_keys
    server = cfg.get("server") or DEFAULT_SERVER
    nncs1 = cfg.get("nncs1") or DEFAULT_NNCS1
    nncs2 = cfg.get("nncs2") or DEFAULT_NNCS2
    env["NX_NET_DNS"] = (f"nncs1-%.n.n.srv.nintendo.net={nncs1},"
                         f"nncs2-%.n.n.srv.nintendo.net={nncs2},*={server}")
    acct = cfg.get("account") or {}
    if acct.get("remember") and (not acct.get("token") or not acct.get("pid")):
        ensure_account_session(cfg)
        acct = cfg.get("account") or {}
    old_pid = cfg.get("local_pid")
    local_pid = ensure_local_pid(cfg)
    if cfg.get("local_pid") != old_pid:
        save_config(cfg)
    if acct.get("pid"):
        env["NX_NEX_PID"] = str(acct["pid"])
        if acct.get("token"):
            env["NX_NEX_TOKEN"] = str(acct["token"])
    else:
        env["NX_NEX_PID"] = local_pid
        env.pop("NX_NEX_TOKEN", None)
    # The old standalone rollback prototype is gone: strip any NX_NET_* inherited from the shell so P4AU always
    # uses its own RED online (rollback is layered inside RED fights by the runtime).
    for key in ("NX_NET_HOST", "NX_NET_JOIN", "NX_NET_RELAY", "NX_NET_ROOM", "NX_NET_LOCAL_PAD", "NX_NET_PORT",
                "NX_NET_DELAY", "NX_NET_VERBOSE", "NX_ROLLBACK"):
        env.pop(key, None)
    log_line(f"\n=== {time.strftime('%Y-%m-%d %H:%M:%S')} launch game user={nick} server={server} "
             f"pid={env.get('NX_NEX_PID', '')} ===")
    cloud_save_sync_before(cfg)
    try:
        (DATA_ROOT / "presence_state.txt").unlink()
    except OSError:
        pass
    presence = None
    try:
        proc = subprocess.Popen([str(GAME_EXE)], env=env)
        try:
            from discord_presence import DiscordPresence
            if cfg.get("discord_presence", True):
                presence = DiscordPresence(
                    app_id=cfg.get("discord_app_id") or os.environ.get("NX_DISCORD_APP_ID") or "",
                    server=server,
                    token=env.get("NX_NEX_TOKEN", ""),
                    data_root=str(DATA_ROOT),
                    log=log_line,
                    large_image=cfg.get("discord_large_image") or "",
                )
                presence.start()
        except Exception as e:
            log_line(f"discord: Rich Presence no disponible: {e}")
        proc.wait()
    except OSError as e:
        ui.error("Jugar", f"No se pudo lanzar el juego:\n{e}")
        return
    finally:
        if presence is not None:
            presence.stop()
        cloud_save_sync_after(cfg)


def configure_server(ui, cfg):
    server = ui.entry("Servidor NEX", "Dirección del servidor NEX (ip:puerto):", cfg.get("server", DEFAULT_SERVER))
    if server is None:
        return
    nncs1 = ui.entry("NNCS 1", "Dirección NNCS 1 (ip:puerto) para el NAT check:", cfg.get("nncs1", DEFAULT_NNCS1))
    if nncs1 is None:
        return
    nncs2 = ui.entry("NNCS 2", "Dirección NNCS 2 (ip:puerto) para el NAT check:", cfg.get("nncs2", DEFAULT_NNCS2))
    if nncs2 is None:
        return
    server, nncs1, nncs2 = server.strip(), nncs1.strip(), nncs2.strip()
    if not server or not nncs1 or not nncs2:
        ui.error("Configuración", "Los tres campos son obligatorios.")
        return
    cfg["server"], cfg["nncs1"], cfg["nncs2"] = server, nncs1, nncs2
    save_config(cfg)
    ui.info("Configuración guardada", f"Servidor NEX: {server}\nNNCS 1: {nncs1}\nNNCS 2: {nncs2}")


def choose_user(ui, cfg):
    users = read_users()
    if not users:
        ui.info("Usuario", "No hay usuarios en private/p4au/users.txt; se usará el usuario por defecto.")
        return
    options = [(f"{i + 1}. {name}", i) for i, name in enumerate(users)]
    value = ui.choose("Elegir usuario", "Cada jugador en red debe usar un usuario distinto:", options,
                      width=460, height=360)
    if value is not None:
        cfg["user_index"] = int(value)
        save_config(cfg)
        ui.info("Usuario", f"Usuario seleccionado: {users[int(value)]}")


def account_show_status(ui, cfg):
    acct = cfg.get("account") or {}
    if not acct.get("pid"):
        ui.info("Cuenta del servidor", "No hay ninguna cuenta iniciada.\nPuedes jugar sin cuenta, o iniciar sesión/crear "
                                      "una cuenta para tener un PID estable y rankings.")
        return
    text = f"Usuario: {acct.get('username', '')}\nNickname: {acct.get('nickname', '')}\nPID: {acct['pid']}"
    text += "\nRecordar usuario y contraseña: " + ("sí" if acct.get("remember") else "no")
    token = acct.get("token", "")
    if token:
        status, obj = http_json(cfg.get("server", DEFAULT_SERVER), "GET", "/api/account/me", token=token)
        if status == 200 and obj.get("ok"):
            text += "\nSesión: válida en el servidor"
        elif status == 401:
            text += "\nSesión: token caducado (vuelve a iniciar sesión)"
        else:
            text += f"\nSesión: no se pudo comprobar ({obj.get('error', status)})"
    ui.info("Cuenta del servidor", text)


def account_action(ui, cfg, register=False):
    server = cfg.get("server", DEFAULT_SERVER)
    username = ui.entry("Cuenta del servidor", "Usuario de la cuenta:", "")
    if not username:
        return
    password = ui.password("Cuenta del servidor", "Contraseña de la cuenta:")
    if password is None:
        return
    nickname = ""
    if register:
        users = read_users()
        default_nick = users[0] if users else username
        nickname = ui.entry("Crear cuenta", "Nickname visible (opcional):", default_nick)
        if nickname is None:
            return
    remember = ui.question("Cuenta del servidor",
                           "¿Recordar usuario y contraseña en este dispositivo?\n"
                           "Se guardarán en private/p4au/launcher.json (solo local).")
    payload = {"username": username, "password": password}
    if register:
        payload["nickname"] = nickname or username
    status, obj = http_json(server, "POST", "/api/account/register" if register else "/api/account/login", payload)
    if status == 200 and obj.get("ok"):
        cfg["account"] = {
            "pid": str(obj.get("pid", "")),
            "token": str(obj.get("token", "")),
            "nickname": str(obj.get("nickname") or nickname or username),
            "username": str(obj.get("username") or username),
            "remember": bool(remember),
            "password": password if remember else "",
        }
        save_config(cfg)
        ui.info("Cuenta del servidor",
                ("Cuenta creada e iniciada.\n" if register else "Sesión iniciada.\n") +
                f"Nickname: {cfg['account']['nickname']}\nPID: {cfg['account']['pid']}")
    else:
        ui.error("Cuenta del servidor", f"No se pudo completar la operación:\n{obj.get('error', f'HTTP {status}')}")


def account_logout(ui, cfg):
    acct = cfg.get("account") or {}
    if not acct:
        ui.info("Cuenta del servidor", "No hay cuenta iniciada.")
        return
    if acct.get("token"):
        http_json(cfg.get("server", DEFAULT_SERVER), "POST", "/api/account/logout", {}, token=acct["token"])
    cfg["account"] = {}
    save_config(cfg)
    ui.info("Cuenta del servidor", "Sesión cerrada y cuenta olvidada en este launcher.")


def ensure_account_session(cfg, timeout=4):
    """Auto-login with locally remembered credentials when the token is missing or expired."""
    acct = cfg.get("account") or {}
    if not isinstance(acct, dict) or not acct.get("remember"):
        return False
    username = str(acct.get("username") or "").strip()
    password = str(acct.get("password") or "")
    if not username or not password:
        return False
    server = cfg.get("server", DEFAULT_SERVER)
    token = str(acct.get("token") or "")
    if token:
        status, obj = http_json(server, "GET", "/api/account/me", token=token, timeout=timeout)
        if status == 200 and obj.get("ok"):
            changed = False
            for key in ("pid", "username", "nickname"):
                val = str(obj.get(key) or "")
                if val and acct.get(key) != val:
                    acct[key] = val
                    changed = True
            if changed:
                cfg["account"] = acct
                save_config(cfg)
            return True
        if status == 0:
            return False  # network unavailable: keep the existing token/session
    status, obj = http_json(server, "POST", "/api/account/login",
                            {"username": username, "password": password}, timeout=timeout)
    if status == 200 and obj.get("ok"):
        acct.update({
            "pid": str(obj.get("pid", "")),
            "token": str(obj.get("token", "")),
            "nickname": str(obj.get("nickname") or username),
            "username": str(obj.get("username") or username),
            "remember": True,
            "password": password,
        })
        cfg["account"] = acct
        save_config(cfg)
        return True
    log_line(f"cuenta: no se pudo iniciar sesion automaticamente: {obj.get('error', f'HTTP {status}')}")
    return False


def account_menu(ui, cfg):
    while True:
        status = "sin iniciar"
        acct = cfg.get("account") or {}
        if acct.get("pid"):
            status = f"{acct.get('nickname') or acct.get('username')} (PID {acct['pid']})"
        choice = ui.choose("Cuenta del servidor", f"Estado actual: {status}\n(opcional para jugar online)",
                           [("Iniciar sesión", "login"), ("Crear cuenta", "register"),
                            ("Ver estado / comprobar sesión", "status"),
                            ("Cerrar sesión / olvidar cuenta", "logout"), ("Volver", "back")],
                           width=480, height=340)
        if choice in (None, "back"):
            return
        if choice == "login":
            account_action(ui, cfg, register=False)
        elif choice == "register":
            account_action(ui, cfg, register=True)
        elif choice == "status":
            account_show_status(ui, cfg)
        elif choice == "logout":
            account_logout(ui, cfg)


def probe_connection_data(cfg):
    server = cfg.get("server", DEFAULT_SERVER)
    status, obj = http_json(server, "GET", "/api/community", timeout=4)
    nex_ok = status == 200 and obj.get("ok")
    if nex_ok:
        cfg["last_motd"] = str(obj.get("motd", "") or "")
        save_config(cfg)
    h1, _ = split_host_port(cfg.get("nncs1", DEFAULT_NNCS1))
    h2, _ = split_host_port(cfg.get("nncs2", DEFAULT_NNCS2))
    n1_ok = udp_probe(h1, 10025)
    n2_ok = udp_probe(h2, 10025)
    distinct = bool(h1) and bool(h2) and h1 != h2
    lines = [f"Servidor NEX ({server}): {'OK' if nex_ok else 'FALLA'}"]
    if nex_ok:
        lines.append(f"  Nombre: {obj.get('name', obj.get('server_name', '?'))}")
        lines.append(f"  MOTD: {obj.get('motd', '')}")
        lines.append(f"  Jugadores online: {obj.get('players_online', '?')} · Salas: {obj.get('rooms_online', '?')}")
    else:
        lines.append(f"  Detalle: {obj.get('error', f'HTTP {status}')}")
    lines += [
        f"NNCS 1 ({h1}:10025 UDP): {'OK' if n1_ok else 'FALLA'}",
        f"NNCS 2 ({h2}:10025 UDP): {'OK' if n2_ok else 'FALLA'}",
    ]
    if not distinct:
        lines.append("NOTA: NNCS 1 y NNCS 2 comparten IP (válido con udp_bind_address en el servidor).")
    ok = nex_ok and n1_ok and n2_ok
    return {"ok": ok, "lines": lines, "server_ok": nex_ok, "nncs1_ok": n1_ok, "nncs2_ok": n2_ok,
            "distinct": distinct, "status": status}


def probe_connection(ui, cfg):
    data = probe_connection_data(cfg)
    lines = data["lines"]
    if data["ok"]:
        ui.info("Prueba de conexión", "\n".join(lines) + "\n\nTodo listo para jugar online.")
    else:
        ui.warn("Prueba de conexión", "\n".join(lines) +
                "\n\nSi el servidor no responde, comprueba la dirección y que el servidor dedicado esté iniciado.")
    return data["ok"]


def open_panel():
    webbrowser.open("http://127.0.0.1:8081/")


def dashboard_state(cfg):
    old_pid = cfg.get("local_pid")
    local_pid = ensure_local_pid(cfg)
    if cfg.get("local_pid") != old_pid:
        save_config(cfg)
    users = read_users()
    idx, nick = selected_user(users, cfg)
    acct = cfg.get("account") or {}
    has_account = bool(acct.get("pid"))
    try:
        exe_display = str(GAME_EXE.relative_to(ROOT))
    except ValueError:
        exe_display = str(GAME_EXE)
    return {
        "version": APP_VERSION,
        "installed": GAME_EXE.is_file(),
        "game_exe": exe_display,
        "prepared": (DATA_ROOT / "gen" / "main").exists(),
        "server": cfg.get("server", DEFAULT_SERVER),
        "nncs1": cfg.get("nncs1", DEFAULT_NNCS1),
        "nncs2": cfg.get("nncs2", DEFAULT_NNCS2),
        "users": users,
        "user_index": idx,
        "user_name": nick,
        "max_users": MAX_LOCAL_USERS,
        "local_pid": local_pid,
        "account": {
            "active": has_account,
            "pid": str(acct.get("pid", "")) if has_account else "",
            "username": str(acct.get("username", "")) if has_account else "",
            "nickname": str(acct.get("nickname", "")) if has_account else "",
            "remember": bool(acct.get("remember")),
            "saved_username": str(acct.get("username", "")) if acct.get("remember") else "",
            "has_saved_password": bool(acct.get("remember") and acct.get("password")),
        },
        "motd": str(cfg.get("last_motd") or ""),
        "last_rom": str(cfg.get("last_rom") or ""),
        "last_update": str(cfg.get("last_update") or ""),
        "last_keys": str(cfg.get("last_keys") or ""),
        "scene_scale": cfg.get("scene_scale") if cfg.get("scene_scale") in ("0.75", "0.5") else "1.0",
        "graphics": cfg.get("graphics") if cfg.get("graphics") in ("medium", "low") else "high",
        "show_fps": bool(cfg.get("show_fps", True)),
        "fullscreen": bool(cfg.get("fullscreen", False)),
        "opt_mode": bool(cfg.get("opt_mode", False)),
        "ost_enabled": bool(cfg.get("ost_enabled", False)),
        "ost_folder": str(DATA_ROOT / "custom_ost"),
        "log_path": str(LOG_PATH),
    }


def dashboard_save_settings(cfg, data):
    # The dashboard sends either the server fields (Online) or the graphics fields (Graficos); absent fields keep
    # their current value.
    server = str(data.get("server", cfg.get("server", DEFAULT_SERVER))).strip()
    nncs1 = str(data.get("nncs1", cfg.get("nncs1", DEFAULT_NNCS1))).strip()
    nncs2 = str(data.get("nncs2", cfg.get("nncs2", DEFAULT_NNCS2))).strip()
    if not server or not nncs1 or not nncs2:
        raise ValueError("Los tres campos (servidor NEX, NNCS 1 y NNCS 2) son obligatorios.")
    keys = ("server", "nncs1", "nncs2", "scene_scale", "graphics", "show_fps", "fullscreen", "opt_mode",
            "ost_enabled")
    old = {k: cfg.get(k) for k in keys}
    cfg["server"], cfg["nncs1"], cfg["nncs2"] = server, nncs1, nncs2
    if "scene_scale" in data:
        cfg["scene_scale"] = data["scene_scale"] if data["scene_scale"] in ("0.75", "0.5") else "1.0"
    if "graphics" in data:
        quality = str(data["graphics"]).strip().lower()
        cfg["graphics"] = quality if quality in ("medium", "low") else "high"
    if "show_fps" in data:
        cfg["show_fps"] = bool(data["show_fps"])
    if "fullscreen" in data:
        cfg["fullscreen"] = bool(data["fullscreen"])
    if "opt_mode" in data:
        cfg["opt_mode"] = bool(data["opt_mode"])
    if "ost_enabled" in data:
        cfg["ost_enabled"] = bool(data["ost_enabled"])
    if not save_config(cfg):
        for k, v in old.items():
            cfg[k] = v
        raise ValueError(f"No se pudo guardar la configuración en {CONFIG_PATH}")
    return dashboard_state(cfg)


def dashboard_select_user(cfg, index):
    users = read_users()
    if not users:
        raise ValueError("No hay usuarios locales. Crea uno primero.")
    idx = int(index) % len(users)
    cfg["user_index"] = idx
    save_config(cfg)
    return dashboard_state(cfg)


def dashboard_add_user(cfg, name):
    add_local_user(name)
    cfg["user_index"] = len(read_users()) - 1
    save_config(cfg)
    return dashboard_state(cfg)


def dashboard_delete_user(cfg, index):
    index = int(index)
    old_index = int(cfg.get("user_index", 0) or 0)
    delete_local_user(index)
    remaining = len(read_users())
    if remaining:
        if index < old_index:
            old_index -= 1
        cfg["user_index"] = max(0, min(old_index, remaining - 1))
    else:
        cfg["user_index"] = 0
    save_config(cfg)
    return dashboard_state(cfg)


def dashboard_regenerate_pid(cfg):
    ensure_local_pid(cfg, force=True)
    save_config(cfg)
    return dashboard_state(cfg)


def dashboard_account(cfg, op, data):
    if op == "cloud_status":
        return dashboard_cloud_status(cfg)
    if op == "cloud_upload":
        return dashboard_cloud_upload(cfg)
    if op == "cloud_restore":
        return dashboard_cloud_restore(cfg)
    if op not in ("login", "register", "logout", "remember"):
        return {"ok": False, "error": "Operación no válida."}
    server = cfg.get("server", DEFAULT_SERVER)
    acct = cfg.get("account") or {}
    if op == "logout":
        if acct.get("token"):
            http_json(server, "POST", "/api/account/logout", {}, token=acct["token"])
        cfg["account"] = {}
        save_config(cfg)
        return {"ok": True, "message": "Sesión cerrada y cuenta olvidada."}
    if op == "remember":
        remember = bool(data.get("remember"))
        new_acct = dict(acct)
        new_acct["remember"] = remember
        if not remember:
            new_acct.pop("password", None)
        cfg["account"] = new_acct
        save_config(cfg)
        if remember:
            msg = ("Se recordarán usuario y contraseña en este equipo."
                   if new_acct.get("password") else "Se recordarán las credenciales al iniciar sesión.")
        else:
            msg = "Ya no se guardará la contraseña en este equipo."
        return {"ok": True, "message": msg}
    username = str(data.get("username", "")).strip()
    password = str(data.get("password", ""))
    remember = bool(data.get("remember"))
    saved_username = str(acct.get("username") or "").strip()
    saved_password = str(acct.get("password") or "")
    if not password and acct.get("remember") and saved_password and username == saved_username:
        password = saved_password
    if not username or not password:
        return {"ok": False, "error": "Usuario y contraseña son obligatorios."}
    payload = {"username": username, "password": password}
    nickname = str(data.get("nickname", "")).strip()
    if op == "register":
        payload["nickname"] = nickname or username
    status, obj = http_json(server, "POST", "/api/account/register" if op == "register" else "/api/account/login",
                            payload)
    if status == 200 and obj.get("ok"):
        cfg["account"] = {
            "pid": str(obj.get("pid", "")),
            "token": str(obj.get("token", "")),
            "nickname": str(obj.get("nickname") or nickname or username),
            "username": str(obj.get("username") or username),
            "remember": remember,
            "password": password if remember else "",
        }
        save_config(cfg)
        return {"ok": True, "message": "Cuenta creada e iniciada." if op == "register" else "Sesión iniciada."}
    return {"ok": False, "error": str(obj.get("error", f"HTTP {status}"))}


def dashboard_log_tail():
    try:
        if LOG_PATH.is_file():
            return LOG_PATH.read_text(encoding="utf-8", errors="replace")[-16000:]
    except OSError:
        pass
    return "Todavía no hay registro."


def open_ost_folder():
    folder = DATA_ROOT / "custom_ost"
    folder.mkdir(parents=True, exist_ok=True)
    opener = _which("xdg-open") or _which("gio")
    if not opener:
        raise RuntimeError("No se encontró xdg-open para abrir la carpeta.")
    cmd = [opener, str(folder)] if opener.endswith("xdg-open") else [opener, "open", str(folder)]
    subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return {"ok": True, "folder": str(folder)}


def run_web_menu(ui, cfg):
    """Modern dashboard window (Yad WebKit / browser); returns False if no web view is available."""
    if not has_display() or (not _which("yad") and not _which("xdg-open")):
        return False
    try:
        from webui import run_dashboard
    except Exception:
        return False
    callbacks = {
        "state": lambda: dashboard_state(cfg),
        "save_settings": lambda data: dashboard_save_settings(cfg, data),
        "select_user": lambda index: dashboard_select_user(cfg, index),
        "add_user": lambda name: dashboard_add_user(cfg, name),
        "delete_user": lambda index: dashboard_delete_user(cfg, index),
        "regenerate_pid": lambda: dashboard_regenerate_pid(cfg),
        "probe": lambda: probe_connection_data(cfg),
        "account": lambda op, data: dashboard_account(cfg, op, data),
        "friends": lambda method, data: dashboard_friends(cfg, method, data),
        "log_tail": dashboard_log_tail,
        "open_panel": open_panel,
        "open_ost": open_ost_folder,
    }
    while True:
        action = run_dashboard(callbacks)
        if action in (None, "quit"):
            return True
        if action == "play":
            play_game(ui, cfg)
            return True
        if action == "install":
            install_game(ui, cfg)
        elif action == "build":
            compile_game(ui, cfg)
        elif action == "deps":
            install_system_dependencies(ui)
        elif action == "update":
            check_for_update(ui, announce_none=True)


def main_menu(ui, cfg):
    while True:
        users = read_users()
        _idx, nick = selected_user(users, cfg)
        acct = cfg.get("account") or {}
        acct_text = (f"{acct.get('nickname') or acct.get('username')} (PID {acct.get('pid')})"
                     if acct.get("pid") else "sin iniciar (opcional)")
        state = "instalado" if GAME_EXE.is_file() else "no instalado (pulsa Instalar juego)"
        text = (f"Servidor NEX: {cfg.get('server')}\n"
                f"NNCS: {cfg.get('nncs1')}  /  {cfg.get('nncs2')}\n"
                f"Usuario: {nick}   ·   Cuenta: {acct_text}\n"
                f"PID local: {cfg.get('local_pid')}\n"
                f"Juego: {state}")
        motd = str(cfg.get("last_motd") or "").strip()
        if motd:
            text += f"\nMOTD: {motd[:180]}"
        options = [
            ("Jugar", "play"),
            ("Instalar juego (ROM + update 1.0.2 + prod.keys) / Reinstalar", "install"),
            ("Compilar de nuevo", "build"),
            ("Instalar dependencias de compilación (sudo)", "deps"),
            ("Configurar servidor", "server"),
            ("Elegir usuario", "user"),
            ("Cuenta del servidor (opcional)", "account"),
            ("Probar conexión", "probe"),
            ("Buscar actualización del launcher", "update"),
            ("Abrir panel web del servidor", "panel"),
            ("Salir", "quit"),
        ]
        choice = ui.choose("P4AU - Launcher", text, options, width=760, height=600)
        if choice in (None, "quit"):
            return
        if choice == "play":
            play_game(ui, cfg)
            return
        if choice == "install":
            install_game(ui, cfg)
        elif choice == "build":
            compile_game(ui, cfg)
        elif choice == "deps":
            install_system_dependencies(ui)
        elif choice == "server":
            configure_server(ui, cfg)
        elif choice == "user":
            choose_user(ui, cfg)
        elif choice == "account":
            account_menu(ui, cfg)
        elif choice == "probe":
            probe_connection(ui, cfg)
        elif choice == "update":
            check_for_update(ui, announce_none=True)
        elif choice == "panel":
            open_panel()


def main():
    data_root()
    ui = UI()
    cfg = load_config()
    if "--print-local-pid" in sys.argv:
        print(ensure_local_pid(cfg))
        return 0
    if "--check" in sys.argv:
        sys_ok, sys_out, priv_ok, priv_out = dependency_status(ui)
        print("system:", "ok" if sys_ok else sys_out)
        print("private:", "ok" if priv_ok else priv_out)
        return 0 if (sys_ok and priv_ok) else 1
    try:
        if "--no-update" not in sys.argv:
            check_for_update(ui)
        ensure_account_session(cfg)
        if "--terminal" not in sys.argv and run_web_menu(ui, cfg):
            return 0
        main_menu(ui, cfg)
    except KeyboardInterrupt:
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
