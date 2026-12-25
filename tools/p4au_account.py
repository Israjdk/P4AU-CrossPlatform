#!/usr/bin/env python3
"""Small CLI for the P4AU private server account API (register/login/me/logout).

Used by launcher.sh and useful for scripts/CI:
    private/venv/bin/python tools/p4au_account.py --server 127.0.0.1:8080 register usuario clave
    private/venv/bin/python tools/p4au_account.py --server 127.0.0.1:8080 login usuario clave
"""
import argparse
import json
import sys
import urllib.error
import urllib.request


def split_server(value, default_port=8080):
    value = (value or "").strip().rstrip("/")
    if value.startswith("http://"):
        value = value[7:]
    elif value.startswith("https://"):
        value = value[8:]
    if value.startswith("["):
        host, _, rest = value[1:].partition("]")
        port = int(rest[1:]) if rest.startswith(":") else default_port
        return host, port
    if ":" in value:
        host, port = value.rsplit(":", 1)
        return host, int(port)
    return value, default_port


def call(server, method, path, payload=None, token=""):
    host, port = split_server(server)
    url = f"http://{host}:{port}{path}"
    data = json.dumps(payload).encode("utf-8") if payload is not None else None
    headers = {"Accept": "application/json"}
    if data is not None:
        headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            body = resp.read().decode("utf-8", "replace")
            return resp.status, json.loads(body or "{}")
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", "replace")
        try:
            obj = json.loads(body or "{}")
        except Exception:
            obj = {"ok": False, "error": body or str(e)}
        return e.code, obj
    except Exception as e:
        return 0, {"ok": False, "error": str(e)}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--server", default="127.0.0.1:8080", help="servidor NEX ip:puerto")
    ap.add_argument("--json", action="store_true", help="salida JSON")
    sub = ap.add_subparsers(dest="command", required=True)
    for name in ("register", "login"):
        p = sub.add_parser(name)
        p.add_argument("username")
        p.add_argument("password")
        if name == "register":
            p.add_argument("--nickname", default="")
    p = sub.add_parser("me")
    p.add_argument("token")
    p = sub.add_parser("logout")
    p.add_argument("token")
    args = ap.parse_args()

    if args.command == "register":
        status, obj = call(args.server, "POST", "/api/account/register", {
            "username": args.username, "password": args.password,
            "nickname": args.nickname or args.username,
        })
    elif args.command == "login":
        status, obj = call(args.server, "POST", "/api/account/login", {
            "username": args.username, "password": args.password,
        })
    elif args.command == "me":
        status, obj = call(args.server, "GET", "/api/account/me", token=args.token)
    else:
        status, obj = call(args.server, "POST", "/api/account/logout", {}, token=args.token)
    if args.json:
        print(json.dumps(obj, ensure_ascii=False))
    elif obj.get("ok"):
        if "pid" in obj:
            print(f"{obj.get('pid')} {obj.get('token', '')} {obj.get('nickname', '')}")
        else:
            print("ok")
    else:
        print(obj.get("error", f"HTTP {status}"), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
