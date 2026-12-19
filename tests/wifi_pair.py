#!/usr/bin/env python3
"""Exercise the same ESP-IDF application on two original ESP32 boards."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import re
import secrets
import sys
import time


class Board:
    def __init__(self, port, name):
        self.port = port
        self.name = name
        self.sleep = False
        self.ready = False

    def wait(self, timeout=22):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            line = self.port.readline()
            if any(fault in line for fault in (b"Guru Meditation", b"ESP_ERROR_CHECK failed",
                    b"assert failed", b"Rebooting...", b"abort() was called", b"DMA error flags",
                    b"watchdog got triggered", b"Brownout", b"CORRUPT HEAP")):
                raise RuntimeError(f"{self.name} reported a firmware fault")
            if b"PS status" in line and b"policy max" in line:
                m = re.search(rb"cycles (\d+), off (\d+) ms.*buffered (\d+).*longest (\d+) us", line)
                if m and int(m[1]) > 0 and int(m[2]) > 0 and int(m[3]) > 0 and int(m[4]) > 300000:
                    self.sleep = True
            if b"WIRE " in line:
                return line.partition(b"WIRE ")[2].strip()
        raise RuntimeError(f"{self.name} timed out")

    def boot(self):
        self.ready = False
        self.sleep = False
        self.port.dtr = False
        self.port.rts = True
        time.sleep(0.14)
        self.port.reset_input_buffer()
        self.port.rts = False
        if self.wait() != b"READY " + self.name.encode():
            raise RuntimeError(f"wrong firmware on {self.name}")
        self.ready = True

    def command(self, op, data=b""):
        self.port.write(op.encode() + data + b"\n")
        self.port.flush()
        line = self.wait()
        result = re.fullmatch(rb"RESULT (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)", line)
        if not result:
            raise RuntimeError(f"invalid {self.name} reply for {op}")
        err, reason, joined, left, probes, replies = map(int, result.groups())
        if err:
            raise RuntimeError(f"{self.name} {op} failed with {err}, disconnect reason {reason}, "
                               f"joins {joined}, leaves {left}, probes {probes}, ping replies {replies}")
        return joined, left, probes, replies


def profiles():
    # Separate, throwaway WPA2 keys and names, never printed or saved.
    return secrets.token_hex(28).encode()


def single(ap, station, hidden=False):
    auth = profiles()
    ap.command("H" if hidden else "A", auth)
    station.command("S", auth)
    station.command("F")
    for attempt in range(2):
        station.command("C")
        joined, left, probes, _ = ap.command("L")
        if joined != attempt + 1 or left != attempt:
            raise RuntimeError(f"{ap.name} did not report the expected client events")
        if ap.name == "cedar" and not probes:
            raise RuntimeError("missing probe request event")
        station.command("U")
        station.command("M")
        time.sleep(2)
        ap.command("P")
        station.command("D")
        ap.command("E")
        print(f"PASS  {station.name} station, {ap.name} {'hidden ' if hidden else ''}AP, "
              f"{'reconnect' if attempt else 'first join'}, DHCP, client AID and ping", flush=True)
    if station.name == "cedar" and not station.sleep:
        raise RuntimeError("no buffered delivery during maximum modem sleep")
    station.command("Q")
    ap.command("Q")


def combined(cedar, reference):
    auth = profiles()
    cedar.command("B", auth)
    reference.command("B", auth)
    for station, ap in ((cedar, reference), (reference, cedar)):
        station.command("C")
        ap.command("L")
    for board in (cedar, reference):
        board.command("U")
        board.command("P")
    cedar.command("D")
    reference.command("E")
    reference.command("U")
    cedar.command("C")
    reference.command("L")
    cedar.command("U")
    reference.command("U")
    cedar.command("K")
    reference.command("X")
    cedar.command("E")
    cedar.command("D")
    reference.command("E")
    reference.command("Q")
    cedar.command("Q")
    print("PASS  Both APSTA links, bidirectional ping and one station reconnect while its AP stays up",
          flush=True)


def run(cedar, reference, case):
    try:
        cedar.boot()
        reference.boot()
        print("Both Wi-Fi test applications are ready", flush=True)
        if case in ("all", "ap"):
            single(cedar, reference)
        if case == "hidden-ap":
            single(cedar, reference, True)
        if case in ("all", "hidden"):
            single(reference, cedar, True)
        if case in ("all", "combined"):
            combined(cedar, reference)
    finally:
        # A reset drops RAM-only settings and leaves each test app idle.
        for board in (cedar, reference):
            if board.ready:
                board.port.rts = True
        time.sleep(0.15)
        for board in (cedar, reference):
            if board.ready:
                board.port.rts = False


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cedar", default="/dev/ttyUSB0")
    parser.add_argument("--reference", default="/dev/ttyUSB1")
    parser.add_argument("--case", choices=("ap", "hidden-ap", "hidden", "combined", "all"), default="all")
    args = parser.parse_args()
    if Path(args.cedar).resolve() == Path(args.reference).resolve():
        parser.error("choose two distinct ports")
    with ExitStack() as stack:
        def board(port, name):
            return Board(stack.enter_context(serial.Serial(port, 115200, timeout=0.25,
                                                            exclusive=True)), name)
        run(board(args.cedar, "cedar"), board(args.reference, "idf"), args.case)


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError) as error:
        sys.exit(str(error))
