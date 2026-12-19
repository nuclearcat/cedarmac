#!/usr/bin/env python3
"""Verify CedarMAC and ESP-IDF frames on two USB-connected ESP32 boards."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import re
import sys
import time
from wifi_pair import Board


class Radio(Board):
    def request(self, line, pattern=rb"STATUS 0"):
        self.port.write(line + b"\n")
        self.port.flush()
        result = self.wait(timeout=7)
        match = re.fullmatch(pattern, result)
        if not match:
            # Never echo the pairing payload or an unknown serial line.
            code = re.fullmatch(rb"STATUS (\d+)", result)
            status = int(code[1]) if code else "unexpected reply"
            raise RuntimeError(f"{self.name} {line[:1].decode()} failed ({status})")
        return match.groups()

    def identity(self):
        return self.request(b"M", rb"MAC ([0-9a-f]{12})")[0]

    def frame(self, line):
        return tuple(map(int, self.request(line, rb"FRAME (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)")))


def pair(cedar, stock):
    cedar.boot()
    stock.boot()
    left, right = cedar.identity(), stock.identity()
    if left == right:
        raise RuntimeError("the boards have the same interface address")
    cedar.request(b"P" + right)
    stock.request(b"P" + left)


def raw(sender, receiver):
    token = 0
    receiver.request(b"S 0")
    for index, rate in enumerate((0, 11, 18, 27)):
        sender.request(f"S {index}".encode())
        time.sleep(0.15)
        for kind, length in ((0, 32), (1, 1500), (2, 256)):
            token += 1
            sent = sender.frame(f"T {token} {length} {kind}".encode())
            got = receiver.frame(f"R {token}".encode())
            if sent != (token, (length - 24) & 255, rate, got[3], 0, 0):
                raise RuntimeError(f"{sender.name} callback {sent}, receiver {got}")
            if got != (token, length, rate, sent[3], 6, 0) or (got[3] == 0x321) != (kind == 1):
                raise RuntimeError(f"{sender.name} received frame mismatch {got}")
        print(f"PASS  {sender.name} raw action, broadcast and data at rate {rate}", flush=True)
    sender.request(b"Q")
    receiver.request(b"Q")


def run(cedar, stock):
    try:
        pair(cedar, stock)
        raw(cedar, stock)
        raw(stock, cedar)
    finally:
        for board in (cedar, stock):
            if board.ready:
                board.port.rts = True
        time.sleep(0.15)
        for board in (cedar, stock):
            if board.ready:
                board.port.rts = False


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cedar", default="/dev/ttyUSB0")
    parser.add_argument("--reference", default="/dev/ttyUSB1")
    args = parser.parse_args()
    if Path(args.cedar).resolve() == Path(args.reference).resolve():
        parser.error("choose two distinct ports")
    with ExitStack() as stack:
        def board(port, name):
            return Radio(stack.enter_context(serial.Serial(port, 115200, timeout=0.25,
                                                            exclusive=True)), name)
        run(board(args.cedar, "cedar"), board(args.reference, "idf"))


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError) as error:
        sys.exit(str(error))
