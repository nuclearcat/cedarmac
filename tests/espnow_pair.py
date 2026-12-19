#!/usr/bin/env python3
"""Verify ESP-NOW delivery between a CedarMAC board and an ESP-IDF test peer."""
import argparse
from contextlib import ExitStack
import re
import secrets
import sys
import time


SIZES = (1, 128, 249, 250, 251, 499, 500, 501, 750, 1000, 1250, 1251, 1470)


class Board:
    def __init__(self, port, role):
        self.port = port
        self.role = role
        self.mac = None
        self.channel = None
        self.broadcast = False

    def wait(self, event, timeout=2):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            line = self.port.readline()
            if any(x in line for x in (b"Guru Meditation", b"ESP_ERROR_CHECK failed",
                                       b"assert failed", b"Rebooting...", b"abort() was called",
                                       b"DMA error flags", b"watchdog got triggered", b"Brownout")):
                raise RuntimeError(f"{self.role} reported a fault")
            if b"PAIR " in line:
                parts = line.split(b"PAIR ", 1)[1].strip().split()
                if event is None:
                    raise RuntimeError(f"{self.role} reported delivery with different keys")
                if not parts or parts[0] != event:
                    raise RuntimeError(f"unexpected event while waiting for {self.role} {event.decode()}")
                return parts[1:]
        if event is not None:
            raise RuntimeError(f"timed out waiting for {self.role} {event.decode()}")

    def boot(self):
        self.broadcast = False
        self.port.dtr = False
        self.port.rts = True
        time.sleep(0.13)
        self.port.reset_input_buffer()
        self.port.rts = False
        parts = self.wait(b"READY", 30)
        if (len(parts) != 4 or parts[0] != self.role.encode() or parts[1] != b"2"
                or not re.fullmatch(rb"[0-9a-f]{12}", parts[3])
                or not re.fullmatch(rb"[0-9]{1,2}", parts[2])):
            raise RuntimeError(f"wrong role, address or ESP-NOW version on {self.role}")
        self.channel = int(parts[2])
        self.mac = parts[3]
        if not 1 <= self.channel <= 11 or int(self.mac[:2], 16) & 1 or not int(self.mac, 16):
            raise RuntimeError(f"invalid address or channel on {self.role}")

    def command(self, line):
        self.port.write(line + b"\n")
        self.port.flush()
        status = self.wait(b"COMMAND", 3)
        if status != [b"0"]:
            raise RuntimeError(f"{self.role} rejected command {line[:1].decode()}")

    def bind(self, other, keys):
        self.command(b"B" + other.mac + keys)

    def set_broadcast(self, enable):
        self.command(b"G1" if enable else b"G0")
        self.broadcast = enable

    def send(self, token, size):
        self.command(f"T{token:02x}{size:04x}".encode())
        if self.wait(b"TX") != [b"1"]:
            if self.broadcast:
                raise RuntimeError(f"{self.role} broadcast failed for {size} bytes")
            raise RuntimeError(f"{self.role} send lacked an ACK for {size} bytes")

    def exchange(self, other, token, size, rate=0, csi_bytes=None):
        self.send(token, size)
        self.check_delivery(other, token, size, rate, csi_bytes)

    def check_delivery(self, other, token, size, rate=0, csi_bytes=None):
        report = other.wait(b"RX")
        if len(report) != 4 + (csi_bytes is not None) or report[:3] != [
                b"1", str(token).encode(), str(size).encode()]:
            raise RuntimeError(f"{other.role} received an unexpected message for {size} bytes")
        if report[3] != str(rate).encode():
            raise RuntimeError(f"{other.role} received an unexpected PHY rate for setting {rate}")
        if csi_bytes is not None and report[4] != str(csi_bytes).encode():
            raise RuntimeError(f"{other.role} expected {csi_bytes} CSI bytes at rate setting {rate}")


def offchannel(cedar, reference):
    cedar.boot()
    reference.boot()
    if cedar.mac == reference.mac:
        raise RuntimeError("expected two different boards")
    away = 1 if cedar.channel != 1 else 6
    reference.command(f"C{away:02x}".encode())
    for name, key in (("clear", b""), ("CCMP", secrets.token_hex(32).encode())):
        cedar.bind(reference, key)
        reference.bind(cedar, key)
        for visitor, peer, ch in ((cedar, reference, away), (reference, cedar, cedar.channel)):
            for cancel in (0, 1):
                time.sleep(0.18)
                visitor.command(f"V{ch:02x}".encode())
                time.sleep(0.08)
                visitor.exchange(peer, 33 + cancel, 128)
                peer.exchange(visitor, 35 + cancel, 251)
                if cancel:
                    visitor.command(b"X")
                visitor.command(f"E{cancel}".encode())
            print(f"PASS  {visitor.role} {name} ESP-NOW ROC, bidirectional traffic and cancel", flush=True)
            for cancel, size in enumerate((1470, 250)):
                time.sleep(0.18)
                token = 41 + cancel
                visitor.command(f"S{ch:02x}{token:02x}{size:04x}".encode())
                if visitor.wait(b"TX") != [b"1"]:
                    raise RuntimeError(f"{visitor.role} off-channel TX lacked an ACK")
                visitor.check_delivery(peer, token, size)
                if cancel:
                    visitor.command(b"X")
                visitor.command(f"E{cancel}".encode())
            print(f"PASS  {visitor.role} {name} ESP-NOW switch, TX completion, duration and cancel",
                  flush=True)
    cedar.command(b"D")
    reference.command(b"D")
    reference.command(f"C{cedar.channel:02x}".encode())
    cedar.bind(reference, b"")
    reference.bind(cedar, b"")
    time.sleep(0.18)
    cedar.exchange(reference, 77, 128)
    reference.exchange(cedar, 78, 128)
    print("PASS  Normal ESP-NOW traffic after returning to the home channel", flush=True)


def reject_mismatch(cedar, reference):
    pmk = secrets.token_hex(16).encode()
    for tx, rx in ((cedar, reference), (reference, cedar)):
        tx.bind(rx, pmk + secrets.token_hex(16).encode())
    time.sleep(0.15)
    for tx, rx in ((cedar, reference), (reference, cedar)):
        tx.send(0, 32)
        rx.wait(None, timeout=0.4)
    print("PASS  Different local keys, ACK without application delivery in both directions", flush=True)


def check_csi(cedar, reference):
    # The reference transmits. Both MACs remain paired and encrypted.
    token = 0
    for mode, name, lengths in (
            (1, "all fields", (0, 128, 256, 256)),
            (2, "legacy only", (0, 128, 128, 128)),
            (3, "HT only", (0, 0, 128, 128)),
            (4, "manual scale", (0, 128, 256, 256)),
            (0, "disabled", (0, 0, 0, 0))):
        cedar.command(f"I{mode}".encode())
        time.sleep(0.15)
        for rate, size in enumerate(lengths):
            reference.command(f"R{rate}".encode())
            for payload in (1, 250, 251, 1470):
                token += 1
                try:
                    reference.exchange(cedar, token, payload, rate, size)
                except RuntimeError as error:
                    raise RuntimeError(f"CSI {name}, {error}") from error
        print(f"PASS  CSI {name}, 16 encrypted deliveries and expected measurements", flush=True)


def check_sizes(name, directions, token, rate=0):
    for size in SIZES:
        for tx, rx in directions:
            token = (token + 1) % 256
            try:
                tx.exchange(rx, token, size, rate)
            except RuntimeError as error:
                raise RuntimeError(f"{name}, {tx.role} sending {size} bytes, {error}") from error
    return token


def pair(cedar, reference, rounds, rates=False, csi=False, broadcast=False, oui=False):
    cedar.boot()
    reference.boot()
    if cedar.mac == reference.mac:
        raise RuntimeError("expected two different boards")
    if cedar.channel != reference.channel:
        reference.command(f"C{cedar.channel:02x}".encode())
    print("Both ESP-NOW v2 endpoints ready", flush=True)
    token = 0
    directions = ((cedar, reference), (reference, cedar))
    for name, key in (("clear", b""), ("CCMP", secrets.token_hex(32).encode()),
                      ("fresh CCMP keys", secrets.token_hex(32).encode())):
        cedar.bind(reference, key)
        reference.bind(cedar, key)
        time.sleep(0.15)
        for _ in range(rounds):
            token = check_sizes(name, directions, token)
        print(f"PASS  {name}, {rounds * len(SIZES)} checked payloads in each direction", flush=True)
        if name == "clear" and broadcast:
            for board in (cedar, reference):
                board.set_broadcast(True)
            token = check_sizes("broadcast", directions, token)
            for board in (cedar, reference):
                board.set_broadcast(False)
            print(f"PASS  broadcast, {len(SIZES)} checked payloads in each direction", flush=True)
        if oui and name in ("clear", "fresh CCMP keys"):
            # The v6.1.1 reference retained its custom OUI on NULL.
            # Test NULL on CedarMAC against the explicit standard value.
            for setting, label in ((b"O1", "custom"), (b"O0", "default")):
                cedar.command(setting)
                reference.command(b"O2" if setting == b"O0" else setting)
                token = check_sizes(f"{name}, {label} OUI", directions, token)
                print(f"PASS  {name}, {label} OUI, {len(SIZES)} payloads in each direction", flush=True)
        if name == "CCMP":
            reject_mismatch(cedar, reference)
    if rates:
        for index, name in enumerate(("6 Mbit/s", "HT20 MCS0", "HT20 MCS0 SGI"), 1):
            for tx, rx in directions:
                tx.command(f"R{index}".encode())
                token = check_sizes(name, ((tx, rx),), token, index)
            print(f"PASS  {name}, {len(SIZES)} checked CCMP payloads in each direction", flush=True)
    if csi:
        check_csi(cedar, reference)
    cedar.command(b"D")
    reference.command(b"D")
    print("PASS  Both test peers removed")


def main():
    import serial
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cedar", default="/dev/ttyUSB0")
    parser.add_argument("--reference", default="/dev/ttyUSB1")
    parser.add_argument("--rounds", type=int, default=1)
    parser.add_argument("--rates", action="store_true", help="also verify 6 Mbit/s and HT20 rates")
    parser.add_argument("--offchannel", action="store_true", help="also verify temporary channel visits")
    parser.add_argument("--csi", action="store_true", help="verify the CedarMAC CSI build")
    parser.add_argument("--broadcast", action="store_true", help="send clear test broadcasts in both directions")
    parser.add_argument("--oui", action="store_true", help="verify custom and restored vendor identifiers")
    args = parser.parse_args()
    if args.rounds < 1 or args.cedar == args.reference:
        parser.error("select distinct ports and a positive number of rounds")
    with ExitStack() as stack:
        def board(path, role):
            port = stack.enter_context(serial.Serial(path, 115200, exclusive=True, timeout=0.2,
                                                     write_timeout=2))
            return Board(port, role)
        a, b = board(args.cedar, "cedar"), board(args.reference, "idf")
        try:
            if args.offchannel:
                offchannel(a, b)
            pair(a, b, args.rounds, args.rates, args.csi, args.broadcast, args.oui)
        finally:
            # Drop any volatile test keys even if an exchange failed.
            for endpoint in (a, b):
                if endpoint.mac:
                    endpoint.port.rts = True
                    time.sleep(0.12)
                    endpoint.port.rts = False


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError) as error:
        sys.exit(f"FAIL  {error}")
