#!/usr/bin/env python3
"""Private-server probe for P4AU's own online (nn::nex): captures every byte the game sends.

The game's online menu resolves its station/hostnames through nn::nsd::Resolve and connects through
nn::socket (both HLE'd in the runtime, see runtime/src/hle_net.cpp). NX_NET_DNS points those names at this
machine, so the first step of building a private server is simply watching what the game says:

    python3 tools/online_probe.py --tcp 80,443,8080,8443,27015 --udp 27015,3478,3479 \
        --log private/p4au/online_capture.log

then, with the game (launcher or directly):

    NX_NET_DNS="*=127.0.0.1" ...   # every name -> this machine (adjust the ports below)

Every TCP/UDP packet is written to the log with a timestamp, the peer address and a hex+ASCII dump. The
game-side half of the same session is in nx.log (the runtime dumps every send/recv there too, rate-limited).

Ports 80/443 need root (or sudo / authbind); the high ports do not. --tcp-hex FILE makes every new TCP
connection receive the file's contents (a canned response) before the probe keeps reading — enough to
script simple experiments once the protocol is half known.

This is stage 1 of docs/online-privado.md: capture. Emulating the backend comes later, once the dumps
show what the game actually asks for.
"""
import argparse
import datetime
import socket
import threading
import time  # noqa: F401  (kept for the sleep loop below)

LOCK = threading.Lock()
LOG = None


def now():
    t = datetime.datetime.now()
    return f"{t.strftime('%H:%M:%S')}.{t.microsecond // 1000:03d}"


def emit(line):
    with LOCK:
        print(line, flush=True)
        if LOG:
            LOG.write(line + "\n")
            LOG.flush()


def dump(tag, peer, data):
    """One hex+ASCII line for up to 256 bytes, plus the total length."""
    n = len(data)
    d = data[:256]
    hexs = " ".join(f"{b:02x}" for b in d)
    asci = "".join(chr(b) if 32 <= b < 127 else "." for b in d)
    emit(f"{now()} {tag} {peer} {n}B: {hexs} |{ asci }|")
    if n > 256:
        emit(f"{now()} {tag} {peer} ... ({n - 256} more bytes not shown)")


def tcp_handle(conn, addr, reply):
    peer = f"{addr[0]}:{addr[1]}"
    emit(f"{now()} TCP  {peer} connected")
    if reply:
        try:
            conn.sendall(reply)
            emit(f"{now()} TCP-> {peer} sent canned response ({len(reply)}B)")
        except OSError as e:
            emit(f"{now()} TCP  {peer} could not send response: {e}")
    total = 0
    try:
        while True:
            data = conn.recv(65536)
            if not data:
                break
            total += len(data)
            dump("TCP<-", peer, data)
    except OSError as e:
        emit(f"{now()} TCP  {peer} recv error: {e}")
    finally:
        conn.close()
        emit(f"{now()} TCP  {peer} closed ({total}B received)")


def tcp_server(port, reply):
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        s.bind(("0.0.0.0", port))
    except OSError as e:
        emit(f"! cannot bind TCP {port}: {e}")
        return
    s.listen(8)
    emit(f"* listening TCP {port}")

    def loop():
        while True:
            try:
                conn, addr = s.accept()
            except OSError:
                return
            threading.Thread(target=tcp_handle, args=(conn, addr, reply), daemon=True).start()

    threading.Thread(target=loop, daemon=True).start()


def udp_server(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        s.bind(("0.0.0.0", port))
    except OSError as e:
        emit(f"! cannot bind UDP {port}: {e}")
        return
    emit(f"* listening UDP {port}")

    def loop():
        seen = {}
        while True:
            try:
                data, addr = s.recvfrom(65536)
            except OSError:
                return
            peer = f"{addr[0]}:{addr[1]}"
            # PRUDP-style floods are normal: rate-limit identical dumps per peer (first 8, then 1 in 64).
            k = seen.get(peer, 0) + 1
            seen[peer] = k
            if k <= 8 or k % 64 == 1:
                dump("UDP<-", peer, data)
            elif k % 64 == 2:
                emit(f"{now()} UDP  {peer} ... ({k} packets so far, dumping 1 in 64)")

    threading.Thread(target=loop, daemon=True).start()


def parse_ports(text):
    out = []
    for part in filter(None, text.replace(" ", "").split(",")):
        if "-" in part:
            a, b = part.split("-", 1)
            out.extend(range(int(a), int(b) + 1))
        else:
            out.append(int(part))
    return out


def main():
    global LOG
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tcp", default="8080,8443,27015", help="comma/range TCP ports to listen on (default 8080,8443,27015)")
    ap.add_argument("--udp", default="27015,3478,3479", help="comma/range UDP ports to listen on (default 27015,3478,3479)")
    ap.add_argument("--log", default="private/p4au/online_capture.log", help="capture file (default private/p4au/online_capture.log)")
    ap.add_argument("--tcp-hex", metavar="FILE", help="send this file's contents to every new TCP connection (canned response)")
    args = ap.parse_args()

    reply = None
    if args.tcp_hex:
        with open(args.tcp_hex, "rb") as f:
            reply = f.read()

    if args.log and args.log != "-":
        LOG = open(args.log, "a", buffering=1)
        emit(f"# capture started {datetime.datetime.now().isoformat(timespec='seconds')} -> {args.log}")

    for p in parse_ports(args.tcp):
        tcp_server(p, reply)
    for p in parse_ports(args.udp):
        udp_server(p)

    emit("* probe ready. Point the game at this machine with NX_NET_DNS, e.g.:")
    emit('    NX_NET_DNS="*=127.0.0.1"   (or specific names: "station.example.com=127.0.0.1,*.srv=127.0.0.1")')
    emit("* Ctrl-C to stop.")
    try:
        while True:
            time.sleep(3600)
    except KeyboardInterrupt:
        emit("# capture stopped")


if __name__ == "__main__":
    main()
