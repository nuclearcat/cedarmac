# SPDX-License-Identifier: MIT
"""Temporary OpenWrt station on the same channel as an existing AP."""
from contextlib import contextmanager
import hashlib
import ipaddress
from pathlib import Path
import re
import select
import shlex
import subprocess
import time


def check_routes(line):
    fields = line.split()
    if not fields or fields[0] != "ROUTES":
        raise RuntimeError("Missing OpenWrt routing table")
    for dest in fields[1:]:
        try:
            route = ipaddress.IPv4Network(dest, strict=False)
        except ValueError:
            raise RuntimeError("Invalid OpenWrt route") from None
        if route.overlaps(ipaddress.IPv4Network("192.168.4.0/23")):
            raise RuntimeError("An OpenWrt route overlaps a test network")


class OpenWrt:
    def __init__(self, peer):
        self.peer = peer

    def read(self, timeout):
        if not select.select([self.peer.stdout], [], [], timeout)[0]:
            raise RuntimeError("OpenWrt station timed out")
        line = self.peer.stdout.readline().decode("ascii", "replace").strip()
        if not line:
            raise RuntimeError("OpenWrt station exited early")
        if re.fullmatch(r"LOSS [0-4]", line):
            raise RuntimeError(f"OpenWrt received {line[-1]}/5 gateway ping replies")
        if re.fullmatch(r"FAIL [a-zA-Z]+", line):
            raise RuntimeError(f"OpenWrt station failed during {line[5:]}")
        return line

    def request(self, message, expected, timeout=12):
        self.peer.stdin.write(message.encode("ascii") + b"\n")
        if self.read(timeout) != expected:
            raise RuntimeError("Unexpected OpenWrt station reply")

    def ping(self):
        self.request("ping", "PONG")

    def counters(self):
        self.peer.stdin.write(b"stats\n")
        row = re.fullmatch(r"RX (\d+) (\d+)", self.read(5))
        if not row:
            raise RuntimeError("Missing OpenWrt interface counters")
        return tuple(map(int, row.groups()))

    @contextmanager
    def receiving(self):
        # Minimal OpenWrt has no UDP listener. Report interface deltas
        # separately from the stock ESP32's numbered datagram check.
        frames, size = self.counters()
        yield
        time.sleep(0.4)  # One more DTIM on the second SSID.
        end, total = self.counters()
        print(f"OpenWrt RX during broadcast test: {end - frames} frames, {total - size} bytes", flush=True)


@contextmanager
def openwrt_client(host, phy, mac, number, auth, channel):
    name = f"link-{number}-".encode() + auth[:8]
    key = auth[8:32] if number == 4 else auth[32:]
    psk = hashlib.pbkdf2_hmac("sha1", key, name, 4096, 32).hex()
    script = Path(__file__).with_suffix(".sh").read_text()
    command = ["ssh", "-T", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
               "-o", "ForwardAgent=no", "-o", "ClearAllForwardings=yes", "-o", "ConnectTimeout=6",
               "-o", "ServerAliveInterval=5", "-o", "ServerAliveCountMax=2",
               "--", host, shlex.join(["sh", "-c", script])]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as peer:
        client = OpenWrt(peer)
        try:
            check_routes(client.read(12))
            # The generated test key travels over stdin, never in either command line.
            client.request(f"{phy} {2407 + 5 * channel} {number} {mac} {name.hex()} {psk}",
                           f"UP {number}", 35)
            yield client
            client.request("exit", "DONE")
        finally:
            # Close stdin even on Ctrl-C and let the remote EXIT trap remove its station.
            try:
                peer.communicate(timeout=12)
            except subprocess.TimeoutExpired:
                peer.kill()
                peer.communicate()
                raise RuntimeError("OpenWrt test station did not stop") from None
        if peer.returncode:
            raise RuntimeError("OpenWrt test station cleanup failed")
