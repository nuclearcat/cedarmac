#!/usr/bin/env python3
"""Verify CedarMAC and ESP-IDF frames on two USB-connected ESP32 boards."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import re
import sys
import time
from wifi_pair import Board


# Preset order in radio_api.c. The reports use ESP32 wifi_phy_rate_t values.
RATES = (0, 11, 18, 27)
ESP_FAIL = -1
ESP_ERR_WIFI_NOT_STOPPED = 0x3003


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

    def set_rate(self, index, *, full=False, expected=0):
        command = "F" if full else "L"
        value, = self.request(f"{command} {index}".encode(), rb"STATUS (\d+)")
        # The firmware prints esp_err_t as an unsigned 32-bit word.
        if int(value) != (expected & 0xffffffff):
            raise RuntimeError(f"{self.name} {command} preset {index} returned {int(value):#x}, "
                               f"expected {expected:#x}")

    def channels(self, current, home):
        values = self.request(b"G", rb"CHANNEL (\d+) (\d+) (\d+) (\d+)")
        pair = tuple(map(int, values))
        if pair != (current, 0, home, 0):
            raise RuntimeError(f"{self.name} wrong active or home channel {pair}")

    def begin(self, command):
        return int(self.request(command.encode(), rb"OP (\d+)")[0])

    def event(self, kind, op, status, channel, context=1):
        reply = self.request(b"E", rb"EVENT (\d+) (\d+) (\d+) (\d+) (\d+)")
        values = tuple(map(int, reply))
        if values != (kind, op, status, channel, context):
            raise RuntimeError(f"{self.name} wrong event or callback {values}")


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
    for index, rate in enumerate(RATES):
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


def rates(sender, receiver):
    """Distinguish return status, reported TX rate and rate measured by the peer."""
    stock = sender.name == "idf"
    receiver.request(b"S 0")
    token = 0

    def sample(stage, index):
        nonlocal token
        token += 1
        # Same 256-byte unicast data fixture at every step. The sender's
        # callback reports body length and the receiver reports total length.
        sent = sender.frame(f"T {token} 256 2".encode())
        got = receiver.frame(f"R {token}".encode())
        rate = RATES[index]
        if sent != (token, 232, rate, got[3], 0, 0) or got != (token, 256, rate, sent[3], 6, 0):
            raise RuntimeError(f"{sender.name} {stage} expected rate {rate}, callback {sent}, peer {got}")

    for index in range(len(RATES)):
        # Three distinct rates expose both an immediate change and one
        # deferred until restart. B starts without another rate request.
        seed = (index + 1) % len(RATES)
        live = (index + 2) % len(RATES)
        sender.set_rate(seed)
        sender.set_rate(index, full=True, expected=ESP_FAIL if stock else 0)
        active = seed if stock else index
        sender.request(b"B")
        sample("before start", active)
        sender.set_rate(live, full=True, expected=0 if stock else ESP_ERR_WIFI_NOT_STOPPED)
        sample("full setter", active)
        sender.request(b"Q")
        sender.request(b"B")
        sample("restart", active)
        sender.set_rate(live)
        sample("rate-only setter", live)
        sender.request(b"Q")
    receiver.request(b"Q")
    print(f"PASS  {sender.name} {token} peer rate checks across both setters and restart", flush=True)


def visit(visitor, peer):
    for board in (visitor, peer):
        board.request(b"S 0")
    visitor.request(b"I")
    visitor.request(b"C 1")
    visitor.channels(1, 1)

    def reply(token, kind):
        sent = peer.frame(f"T {token} 40 {kind}".encode())
        got = visitor.frame(f"V {token}".encode())
        if sent != (token, 16, 0, got[3], 0, 0) or got != (token, 16, 0, sent[3], 6, 0):
            raise RuntimeError(f"{visitor.name} action RX {got}, peer TX {sent}")

    start = time.monotonic()
    op = visitor.begin("O 6 500 0")
    time.sleep(0.075)
    visitor.channels(6, 1)
    reply(41, 0)
    reply(42, 1)
    visitor.event(0, op, 0, 6)
    elapsed = time.monotonic() - start
    if not 0.46 <= elapsed <= 1.25:
        raise RuntimeError(f"{visitor.name} ROC duration {elapsed:.3f} s")
    visitor.channels(1, 1)
    op = visitor.begin("O 6 1800 3")
    time.sleep(0.075)
    visitor.channels(6, 1)
    visitor.request(f"X 0 {op} 6".encode())
    visitor.event(1, op, 1, 0)
    visitor.channels(1, 1)
    print(f"PASS  {visitor.name} ROC, unicast and broadcast RX, duration and cancellation", flush=True)

    for token, length, flags in ((51, 120, 0), (52, 128, 1)):
        op = visitor.begin(f"A {token} {length} 6 {1800 if flags else 500} {flags}")
        visitor.event(2, op, 0, 6)
        got = peer.frame(f"R {token}".encode())
        if got != (token, length, 0, got[3], 6, 0):
            raise RuntimeError(f"{visitor.name} action TX mismatch {got}")
        visitor.channels(6, 1)
        if flags:
            visitor.request(f"X 1 {op} 6".encode())
        else:
            reply(43, 0)
        visitor.event(2, op, 3 if flags else 2, 6)
        visitor.channels(1, 1)
    print(f"PASS  {visitor.name} action TX, response, no-ACK, cancellation and home channel", flush=True)
    visitor.request(b"Q")
    peer.request(b"Q")


def run(cedar, stock, case):
    try:
        pair(cedar, stock)
        for test in (raw, rates, visit):
            if case in ("all", test.__name__):
                test(cedar, stock)
                test(stock, cedar)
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
    parser.add_argument("--case", choices=("all", "raw", "rates", "visit"), default="all")
    args = parser.parse_args()
    if Path(args.cedar).resolve() == Path(args.reference).resolve():
        parser.error("choose two distinct ports")
    with ExitStack() as stack:
        def board(port, name):
            return Radio(stack.enter_context(serial.Serial(port, 115200, timeout=0.25,
                                                            exclusive=True)), name)
        run(board(args.cedar, "cedar"), board(args.reference, "idf"), args.case)


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError) as error:
        sys.exit(str(error))
