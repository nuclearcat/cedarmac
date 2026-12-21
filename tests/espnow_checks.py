#!/usr/bin/env python3
"""Verify the optional ESP-NOW controls on two isolated CedarMAC endpoints."""
import argparse
from pathlib import Path
import secrets
import sys
import time

from espnow_pair import Board


def reply(board, key, size):
    values = board.wait(key, 3)
    if len(values) != size or not all(v.isdigit() and len(v) <= 10 for v in values):
        raise RuntimeError(f"Invalid {key.decode()} result")
    return list(map(int, values))


def search(sensor, command, status, channel):
    sensor.port.write(b"Y" + command + b"\n")
    if reply(sensor, b"SEARCH", 2) != [status, channel] or reply(sensor, b"COMMAND", 1) != [0]:
        raise RuntimeError("Unexpected ESP-NOW recovery result or final channel")


def delivery(sensor, gateway, online):
    sensor.port.write(b"YA\n" if online else b"YF\n")
    expected = [(0, 1, 0)] if online else [(1, 1, 0), (1, 7, 6), (2, 0, 0)]
    elapsed = []
    for status, attempts, retries in expected:
        code, count, repeated, us = reply(sensor, b"DELIVERY", 4)
        if online and (code, count, repeated) == (1, 1, 0):
            raise RuntimeError(f"No ACK from the live peer on the single attempt ({us} us)")
        if (code, count, repeated) != (status, attempts, retries) or not us:
            raise RuntimeError(f"Unexpected ESP-NOW status {code}, attempts {count}, retries {repeated}")
        elapsed.append(us)
    if reply(sensor, b"COMMAND", 1) != [0]:
        raise RuntimeError("Per-peer totals disagree with send callbacks")
    if online:
        sensor.check_delivery(gateway, 73, 1)
    elif elapsed[1] < 35000 or elapsed[2] < 100:
        raise RuntimeError("Missing retry delay or early packet expiry")
    else:
        print(f"PASS  Offline send {elapsed[0]} us, six retries {elapsed[1]} us, "
              f"queued expiry {elapsed[2]} us without a radio attempt")


def pair(sensor, gateway):
    keys = secrets.token_hex(32).encode()
    sensor.bind(gateway, keys)
    gateway.bind(sensor, keys)


def schedule(sensor, gateway, mode):
    sensor.port.write(b"YI\n")
    first = reply(sensor, b"DELIVERY", 4)
    second = reply(sensor, b"DELIVERY", 4)
    if reply(sensor, b"COMMAND", 1) != [0]:
        raise RuntimeError("Wrong completion order or offline peer counters")
    offline, live = (second, first) if mode == "independent" else (first, second)
    if offline[:3] != [1, 7, 6] or offline[3] < 35000:
        raise RuntimeError("Offline destination did not use its retry budget")
    if mode == "independent":
        if live[:3] not in ([0, 1, 0], [0, 2, 1]) or not live[3]:
            raise RuntimeError("Live peer missed the update during the retry wait")
        sensor.check_delivery(gateway, 74, 1)
        outcome = "ACK"
    else:
        if live[:3] != [2, 0, 0] or live[3] < 30000:
            raise RuntimeError("FIFO control did not expire behind the offline peer")
        outcome = "expiry"
    print(f"PASS  {mode} live peer {outcome} at {live[3]} us, offline peer failed at {offline[3]} us")


def checks(sensor, gateway, mode=None):
    sensor.boot()
    gateway.boot()
    if sensor.mac == gateway.mac or (sensor.channel, gateway.channel) != (1, 11):
        raise RuntimeError("Use separate boards, starting on channels 1 and 11")
    sensor.command(b"YP")  # The sensor's inactive SoftAP address and 31 unused entries.
    pair(sensor, gateway)
    gateway.command(b"YG")
    search(sensor, b"C", 2, sensor.channel)
    # Start in contact on channel 1. The gateway must never advertise
    # a temporary visit as its home, even if the probe gets a MAC ACK.
    gateway.command(b"V01")
    time.sleep(0.08)
    gateway.exchange(sensor, 24, 64)
    search(sensor, b"H", 1, sensor.channel)
    print("PASS  Cancel and an unconfirmed channel both restore the original channel", flush=True)
    sensor.schedule(65535, 40)
    time.sleep(0.16)
    gateway.expect_asleep(sensor)
    gateway.command(b"X")
    gateway.command(b"E1")
    search(sensor, b"S", 0, gateway.channel)
    sensor.schedule(0, 65535)
    search(sensor, b"H", 0, gateway.channel)
    print("PASS  Sleeping sensor followed the gateway from 1 to 11 and confirmed it at home", flush=True)
    for i in range(2):
        delivery(sensor, gateway, True)
        gateway.exchange(sensor, 30 + i, 250)
        if i == 0:
            sensor.command(b"D")
            gateway.command(b"D")
            pair(sensor, gateway)
    print("PASS  Encrypted traffic in both directions through slot 33 and after reuse", flush=True)
    if mode:
        schedule(sensor, gateway, mode)
    # Hold only the test gateway in reset to make its address unreachable.
    gateway.port.rts = True
    time.sleep(0.16)
    delivery(sensor, gateway, False)
    search(sensor, b"S", 1, gateway.channel)
    print("PASS  Offline search returns to the last confirmed channel")
    print("PASS  Attempts, retries, expiry and ordinary send callbacks match per-peer counters")


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sensor", default="/dev/ttyUSB0")
    parser.add_argument("--gateway", default="/dev/ttyUSB1")
    parser.add_argument("--schedule", choices=("fifo", "independent"),
                        help="also check a live peer queued behind an offline destination")
    args = parser.parse_args()
    if Path(args.sensor).resolve() == Path(args.gateway).resolve():
        parser.error("select two different boards")
    opts = dict(baudrate=115200, timeout=0.2, write_timeout=2, exclusive=True)
    with serial.Serial(args.sensor, **opts) as a, serial.Serial(args.gateway, **opts) as b:
        try:
            checks(Board(a, "cedar"), Board(b, "cedar"), args.schedule)
        finally:
            a.rts = b.rts = True
            time.sleep(0.15)
            a.rts = b.rts = False


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError) as error:
        sys.exit(f"FAIL  {error}")
