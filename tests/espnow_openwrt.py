#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check clear ESP-NOW unicast between one USB test board and an OpenWrt AP."""
import argparse
import os
import re
import secrets
import select
import shlex
import subprocess
import sys
import time

from espnow_pair import Board, SIZES


def payload(token, size):
    # Same pattern as tests/espnow_peer/main/endpoint.c.
    return bytes((token ^ (37 * i) ^ (i >> 8)) & 255 for i in range(size))


class Router:
    def __init__(self, process):
        self.process = process
        self.buffer = b""
        monitor = re.fullmatch(rb"MONITOR (active|shared) ([1-9]|10|11)", self.read(15))
        addr = re.fullmatch(rb"READY ([0-9a-f]{12})", self.read())
        if not monitor or not addr:
            raise RuntimeError("Invalid OpenWrt monitor status")
        self.channel = int(monitor[2])
        self.mac = addr[1]
        print(f"OpenWrt {monitor[1].decode()} monitor on channel {self.channel}", flush=True)

    def read(self, timeout=3):
        end = time.monotonic() + timeout
        while b"\n" not in self.buffer:
            left = end - time.monotonic()
            if left <= 0 or not select.select([self.process.stdout], [], [], left)[0]:
                raise RuntimeError("Timed out waiting for OpenWrt")
            chunk = os.read(self.process.stdout.fileno(), 4096)
            if not chunk or len(self.buffer) > 3000:
                raise RuntimeError("OpenWrt stopped or sent an invalid line")
            self.buffer += chunk
        line, self.buffer = self.buffer.split(b"\n", 1)
        return line

    def send(self, token, size):
        self.process.stdin.write(payload(token, size).hex().encode() + b"\n")
        self.process.stdin.flush()
        if self.read() != f"QUEUED {size}".encode():
            raise RuntimeError(f"OpenWrt did not queue {size} bytes or received extra data")

    def check(self, token, size):
        if self.read() != b"RX " + payload(token, size).hex().encode():
            raise RuntimeError(f"Unexpected OpenWrt payload for {size} bytes")


def exchange(board, router, rounds, sizes):
    if board.channel != router.channel:
        if board.role != "idf":
            raise RuntimeError(f"Build CedarMAC with CONFIG_CEDARMAC_NOW_CHANNEL={router.channel}")
        board.command(f"C{router.channel:02x}".encode())
    board.bind(router, b"")
    time.sleep(0.2)
    token = secrets.randbelow(256)
    for n in range(rounds):
        acked = 0
        for index, size in enumerate(sizes, start=1):
            try:
                token = (token + 1) & 255
                router.send(token, size)
                # The board checks addresses, rate, length and every byte.
                report = board.wait(b"RX")
                if report != [b"1", str(token).encode(), str(size).encode(), b"0"]:
                    raise RuntimeError(f"Unexpected ESP32 report: {report!r}")
                token = (token + 1) & 255
                # Some AP radios deliver the payload without acknowledging it.
                # Count the TX status separately from the verified RX data.
                board.command(f"T{token:02x}{size:04x}".encode())
                status = board.wait(b"TX")
                if status not in ([b"1"], [b"0"]):
                    raise RuntimeError("Invalid ESP32 transmit status")
                acked += status == [b"1"]
                router.check(token, size)
            except RuntimeError as exc:
                raise RuntimeError(f"Round {n + 1}, {size} bytes: {exc}") from None
            if len(sizes) > len(SIZES):
                time.sleep(0.05)  # Leave airtime for the AP during a full sweep.
                if index % 250 == 0:
                    print(f"Verified {index}/{len(sizes)} lengths each way", flush=True)
        print(f"PASS  Round {n + 1}: {len(sizes)} messages each way ({board.role}), "
              f"{acked}/{len(sizes)} ESP32 sends ACKed", flush=True)
    board.command(b"D")


def run(args, board):
    board.boot()
    peer = bytes.fromhex(board.mac.decode()).hex(":")
    command = ["ssh", "-T", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
               "-o", "ForwardAgent=no", "-o", "ClearAllForwardings=yes", "-o", "ConnectTimeout=6",
               "--", args.host, shlex.join([args.runner, args.ap, peer])]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as process:
        try:
            exchange(board, Router(process), args.rounds,
                     range(1, 1471) if args.length_sweep else SIZES)
        finally:
            try:
                process.communicate(timeout=8)  # EOF removes the temporary interface.
            except subprocess.TimeoutExpired:
                process.kill()
                process.communicate()
                raise RuntimeError("OpenWrt monitor did not stop") from None
        if process.returncode:
            raise RuntimeError("OpenWrt monitor cleanup failed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, help="SSH destination, e.g. root@router")
    parser.add_argument("--ap", required=True, help="active 2.4 GHz AP, e.g. phy1-ap0")
    parser.add_argument("--runner", default="/tmp/cedar-now/run.sh")
    parser.add_argument("--port", required=True, help="USB port to reset")
    parser.add_argument("--role", choices=("idf", "cedar"), required=True)
    parser.add_argument("--rounds", type=int, default=1)
    parser.add_argument("--length-sweep", action="store_true")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    import serial
    with serial.Serial(args.port, 115200, timeout=0.15, write_timeout=2, exclusive=True) as port:
        board = Board(port, args.role)
        try:
            run(args, board)
        finally:
            if board.mac:
                port.rts = True
                time.sleep(0.13)
                port.rts = False


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError) as error:
        sys.exit(f"FAIL  {error}")
