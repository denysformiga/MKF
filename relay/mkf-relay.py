#!/usr/bin/env python3
# SPDX-FileCopyrightText: (C) 2026 MKF
# SPDX-License-Identifier: MIT
"""MKF relay: wakes computers on the home network for the MKF phone app.

Runs on an always-reachable Linux machine at home that is on Tailscale. The
phone, from anywhere, asks it over Tailscale to send a Wake-on-LAN packet on
the local network (which the phone cannot do from outside), or whether a
computer answers on the local network.

Protocol: one JSON line request, one JSON line reply, on TCP port 24805 of
the machine's Tailscale address only. Every request carries the token from
/etc/mkf-relay.json (shown by install.sh), so only paired phones are served.

  {"t":"hello","token":...}                                -> {"ok":true,"name":...}
  {"t":"wake","token":...,"mac":"AA:BB:CC:DD:EE:FF"}       -> {"ok":true}
  {"t":"probe","token":...,"hosts":["192.168.0.10"],"port":24802}
                                                           -> {"ok":true,"up":true}
"""

import hmac
import ipaddress
import json
import os
import re
import socket
import socketserver
import subprocess
import sys
import threading
import time

CONFIG = os.environ.get("MKF_RELAY_CONFIG", "/etc/mkf-relay.json")
TAILSCALE_NET = ipaddress.ip_network("100.64.0.0/10")


def log(message):
    print(message, flush=True)


def load_config():
    with open(CONFIG, encoding="utf-8") as f:
        config = json.load(f)
    if not config.get("token"):
        raise SystemExit("no token in " + CONFIG)
    config.setdefault("port", 24805)
    return config


def tailscale_address():
    """The machine's Tailscale IPv4 address, or None while Tailscale is not up."""
    try:
        out = subprocess.run(["tailscale", "ip", "-4"], capture_output=True, text=True, timeout=5).stdout
        for line in out.split():
            if ipaddress.ip_address(line.strip()) in TAILSCALE_NET:
                return line.strip()
    except Exception:
        pass
    # fall back to an interface address in the Tailscale range
    try:
        out = subprocess.run(["ip", "-o", "-4", "addr", "show"], capture_output=True, text=True, timeout=5).stdout
        for address in re.findall(r"inet (\d+\.\d+\.\d+\.\d+)/", out):
            if ipaddress.ip_address(address) in TAILSCALE_NET:
                return address
    except Exception:
        pass
    return None


def lan_broadcasts():
    """Broadcast addresses of the local networks (not Tailscale)."""
    addresses = {"255.255.255.255"}
    try:
        out = subprocess.run(["ip", "-o", "-4", "addr", "show"], capture_output=True, text=True, timeout=5).stdout
        for line in out.splitlines():
            match = re.search(r"inet (\d+\.\d+\.\d+\.\d+)/\d+ brd (\d+\.\d+\.\d+\.\d+)", line)
            if match and ipaddress.ip_address(match.group(1)) not in TAILSCALE_NET:
                addresses.add(match.group(2))
    except Exception:
        pass
    return sorted(addresses)


def wake(mac):
    digits = re.sub(r"[^0-9a-fA-F]", "", mac)
    if len(digits) != 12:
        raise ValueError("endereço MAC inválido")
    packet = b"\xff" * 6 + bytes.fromhex(digits) * 16
    targets = lan_broadcasts()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        for _ in range(3):
            for address in targets:
                for port in (9, 7):
                    try:
                        s.sendto(packet, (address, port))
                    except OSError:
                        pass
            time.sleep(0.2)
    log(f"wake {mac} via {', '.join(targets)}")


def probe(hosts, port):
    for host in hosts:
        try:
            with socket.create_connection((host, port), timeout=1.5):
                return True
        except OSError:
            continue
    return False


class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        self.request.settimeout(10)
        try:
            request = json.loads(self.rfile.readline(65536) or b"{}")
            if not hmac.compare_digest(str(request.get("token", "")), self.server.token):
                reply = {"ok": False, "err": "código da ponte incorreto"}
            elif request.get("t") == "hello":
                reply = {"ok": True, "name": socket.gethostname(), "v": 1}
            elif request.get("t") == "wake":
                wake(str(request.get("mac", "")))
                reply = {"ok": True}
            elif request.get("t") == "probe":
                hosts = [str(h) for h in request.get("hosts", []) if h][:8]
                reply = {"ok": True, "up": probe(hosts, int(request.get("port", 24802)))}
            else:
                reply = {"ok": False, "err": "pedido desconhecido"}
        except Exception as e:  # noqa: BLE001 - reply with the reason
            reply = {"ok": False, "err": str(e)}
        self.wfile.write((json.dumps(reply) + "\n").encode())


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    config = load_config()
    address = None
    while address is None:
        address = os.environ.get("MKF_RELAY_BIND") or tailscale_address()
        if address is None:
            log("waiting for Tailscale...")
            time.sleep(5)
    server = Server((address, int(config["port"])), Handler)
    server.token = str(config["token"])
    log(f"MKF relay listening on {address}:{config['port']}")

    # if the Tailscale address changes (or goes away), restart through systemd
    def watch():
        while True:
            time.sleep(30)
            if not os.environ.get("MKF_RELAY_BIND") and tailscale_address() != address:
                log("Tailscale address changed, restarting")
                server.shutdown()
                return

    threading.Thread(target=watch, daemon=True).start()
    server.serve_forever()
    sys.exit(1)


if __name__ == "__main__":
    main()
