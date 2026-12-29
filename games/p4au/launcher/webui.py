#!/usr/bin/env python3
"""Local web dashboard bridge for the P4AU PC launcher.

Serves a small offline HTML/CSS dashboard on 127.0.0.1 and displays it in a dedicated Yad WebKit window
(falling back to the default browser when Yad is unavailable). The page talks JSON to this local server; the
launcher keeps all game/build/network logic and only returns the action the user clicked (play/install/build/deps/
update/quit). No external network resources or CDNs are used.
"""
from __future__ import annotations

import json
import queue
import shutil
import subprocess
import threading
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

DASHBOARD_PATH = Path(__file__).with_name("dashboard.html")
ASSETS_DIR = Path(__file__).with_name("assets")
ALLOWED_ACTIONS = {"play", "install", "build", "deps", "update", "quit"}


class DashboardServer:
    def __init__(self, callbacks):
        self.callbacks = callbacks
        self.actions = queue.Queue()
        self.lock = threading.Lock()
        self.httpd = None
        self.port = 0

    def start(self):
        callbacks = self.callbacks
        actions = self.actions
        lock = self.lock

        class Handler(BaseHTTPRequestHandler):
            server_version = "P4AULauncher/1.2.8"

            def log_message(self, *args):
                pass

            def _send(self, status, body, content_type):
                if isinstance(body, str):
                    body = body.encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                try:
                    self.wfile.write(body)
                except OSError:
                    pass

            def _json(self, status, obj):
                self._send(status, json.dumps(obj, ensure_ascii=False), "application/json; charset=utf-8")

            def _read_json(self):
                try:
                    length = int(self.headers.get("Content-Length", "0") or 0)
                except ValueError:
                    length = 0
                raw = self.rfile.read(max(0, length)) if length else b"{}"
                try:
                    return json.loads(raw.decode("utf-8", "replace") or "{}")
                except Exception:
                    return {}

            def do_GET(self):
                path = self.path.split("?", 1)[0]
                try:
                    if path in ("/", "/index.html"):
                        html = DASHBOARD_PATH.read_bytes()
                        return self._send(200, html, "text/html; charset=utf-8")
                    if path in ("/assets/aigis_icon.png", "/assets/aigis_hero.jpg", "/favicon.ico"):
                        name = "aigis_icon.png" if path == "/favicon.ico" else path.rsplit("/", 1)[-1]
                        asset = ASSETS_DIR / name
                        if asset.is_file():
                            ctype = "image/png" if name.endswith(".png") else "image/jpeg"
                            return self._send(200, asset.read_bytes(), ctype)
                        return self._send(404, b"", "image/png")
                    if path == "/api/state":
                        with lock:
                            state = callbacks["state"]()
                        state["ok"] = True
                        return self._json(200, state)
                    if path == "/api/friends":
                        result = callbacks["friends"]("GET", {})
                        return self._json(200, result)
                    if path == "/api/log":
                        with lock:
                            text = callbacks.get("log_tail", lambda: "")()
                        return self._json(200, {"ok": True, "text": text})
                    return self._json(404, {"ok": False, "error": "not found"})
                except Exception as e:
                    return self._json(500, {"ok": False, "error": str(e)})

            def do_POST(self):
                path = self.path.split("?", 1)[0]
                data = self._read_json()
                try:
                    with lock:
                        if path == "/api/config":
                            try:
                                state = callbacks["save_settings"](data)
                            except ValueError as e:
                                return self._json(400, {"ok": False, "error": str(e)})
                            state["ok"] = True
                            return self._json(200, state)
                        if path == "/api/user":
                            try:
                                action = str(data.get("action", "select"))
                                if action == "add":
                                    state = callbacks["add_user"](str(data.get("name", "")))
                                elif action == "delete":
                                    state = callbacks["delete_user"](int(data.get("index", -1)))
                                else:
                                    state = callbacks["select_user"](int(data.get("index", 0)))
                            except (TypeError, ValueError) as e:
                                return self._json(400, {"ok": False, "error": str(e)})
                            state["ok"] = True
                            return self._json(200, state)
                        if path == "/api/pid":
                            state = callbacks["regenerate_pid"]()
                            state["ok"] = True
                            return self._json(200, state)
                        if path == "/api/probe":
                            result = callbacks["probe"]()
                            result["ok"] = bool(result.get("ok"))
                            return self._json(200, result)
                        if path == "/api/friends":
                            result = callbacks["friends"]("POST", data)
                            return self._json(200, result)
                        if path == "/api/account":
                            result = callbacks["account"](str(data.get("op", "")), data)
                            return self._json(200, result)
                        if path == "/api/panel":
                            try:
                                callbacks.get("open_panel", lambda: None)()
                                return self._json(200, {"ok": True})
                            except Exception as e:
                                return self._json(500, {"ok": False, "error": str(e)})
                        if path == "/api/open_ost":
                            try:
                                result = callbacks["open_ost"]()
                                return self._json(200, {"ok": True, "folder": result.get("folder", "")})
                            except Exception as e:
                                return self._json(500, {"ok": False, "error": str(e)})
                        if path == "/api/action":
                            action = str(data.get("action", ""))
                            if action not in ALLOWED_ACTIONS:
                                return self._json(400, {"ok": False, "error": "acción no válida"})
                            actions.put(action)
                            return self._json(200, {"ok": True})
                    return self._json(404, {"ok": False, "error": "not found"})
                except Exception as e:
                    return self._json(500, {"ok": False, "error": str(e)})

        class Server(ThreadingHTTPServer):
            daemon_threads = True
            allow_reuse_address = True

        self.httpd = Server(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def stop(self):
        if self.httpd is not None:
            try:
                self.httpd.shutdown()
                self.httpd.server_close()
            except Exception:
                pass
            self.httpd = None


def _has_display():
    import os
    return bool(os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"))


def run_dashboard(callbacks):
    """Show the dashboard and block until an action is chosen or the window is closed.

    Returns one of play/install/build/deps/update/quit, or None if no graphical web view could be opened.
    """
    if not _has_display():
        return None
    server = DashboardServer(callbacks)
    try:
        server.start()
        url = f"http://127.0.0.1:{server.port}/"
        yad = shutil.which("yad")
        proc = None
        if yad:
            cmd = [
                yad, "--html", "--title=P4AU Launcher", "--borders=0",
                "--width=1080", "--height=730", "--disable-search", "--no-buttons",
                f"--uri={url}",
            ]
            try:
                proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            except Exception:
                proc = None
        if proc is None:
            if not webbrowser.open(url):
                return None
            while True:
                return server.actions.get()
        while True:
            try:
                return server.actions.get(timeout=0.15)
            except queue.Empty:
                if proc.poll() is not None:
                    return None
    finally:
        try:
            if 'proc' in locals() and proc is not None and proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=1.5)
                except Exception:
                    proc.kill()
        except Exception:
            pass
        server.stop()
