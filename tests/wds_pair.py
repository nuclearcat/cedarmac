#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise two ESP32 radios with the same WDS test firmware on both."""
import argparse
import os
import secrets
import time

import serial


def reset(port):
    port.dtr = False
    port.rts = True
    time.sleep(0.15)
    port.reset_input_buffer()
    port.rts = False


def expect(port, result, timeout=20):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        line = port.readline().strip()
        if line == b"WDS " + result:
            return
        if line.startswith(b"WDS ") or b"abort()" in line or b"Guru Meditation" in line:
            break
    raise RuntimeError(f"{port.port} did not report WDS {result.decode()}")


def run(ap, station):
    code = secrets.token_hex(20).encode()
    reset(ap)
    expect(ap, b"READY")
    ap.write(b"A" + code)
    expect(ap, b"AP")
    for attempt in (1, 2):
        reset(station)
        expect(station, b"READY")
        station.write(b"S" + code)
        expect(station, b"LEASES", timeout=45)
        ap.write(b"g")
        expect(ap, b"PASS")
        expect(station, b"PASS")
        station.write(b"q")
        expect(station, b"LEFT")
        print(f"PASS  WPA2 WDS join {attempt}, three distinct leases, "
              "five pings each way on all three interfaces", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ap", required=True, help="CedarMAC AP serial port")
    parser.add_argument("--station", required=True, help="CedarMAC station serial port")
    args = parser.parse_args()
    if os.path.samefile(args.ap, args.station):
        parser.error("Choose two different serial ports")
    with serial.Serial(args.ap, 115200, timeout=0.2, exclusive=True) as ap, \
            serial.Serial(args.station, 115200, timeout=0.2, exclusive=True) as station:
        try:
            run(ap, station)
        finally:
            reset(station)
            reset(ap)


if __name__ == "__main__":
    main()
