#!/usr/bin/env python3
"""Linux end of wifi_pair.py's single-peer Classic Bluetooth test."""
import re
import select
import socket
import struct
import subprocess
import sys
import time


def client():
    controllers = subprocess.check_output(["bluetoothctl", "list"], timeout=5, text=True)
    addresses = re.findall(r"^Controller ((?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}) ", controllers, re.M)
    if len(addresses) != 1:
        raise RuntimeError("expected one Bluetooth controller")
    print("CONTROLLER", addresses[0].replace(":", "").lower(), flush=True)
    if not select.select([sys.stdin], [], [], 20)[0]:
        raise RuntimeError("no target received")
    target = sys.stdin.readline().strip()
    if not re.fullmatch(r"06(?::[0-9a-f]{2}){5}", target):
        raise RuntimeError("invalid test address")

    with socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP) as sock:
        sock.settimeout(13)
        sock.connect((target, 0x1001))
        sock.settimeout(2.5)
        deadline = time.monotonic() + 160
        seq = 0
        while time.monotonic() < deadline:
            seq += 1
            msg = struct.pack("<28sI", b"CedarMAC Classic", seq)
            if sock.send(msg) != len(msg) or sock.recv(64) != msg:
                raise RuntimeError(f"incorrect L2CAP echo {seq}")
            if seq == 1:
                print("CONNECTED", flush=True)
            # End on stdin EOF, including when the SSH session goes away.
            if select.select([sys.stdin], [], [], 0.1)[0]:
                print("VERIFIED", seq, flush=True)
                return
        raise RuntimeError("L2CAP test time limit exceeded")


if __name__ == "__main__":
    try:
        client()
    except (RuntimeError, OSError, subprocess.SubprocessError) as error:
        sys.exit(f"Classic peer failed: {error}")
