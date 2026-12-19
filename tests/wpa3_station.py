#!/usr/bin/env python3
"""Test a private WPA3 network with the RAM-only station app over a trusted USB cable."""
import argparse
import getpass
import re
import sys
import time
import warnings


def send_profile(port, ssid, password, country="01", channel=0):
    if not 1 <= len(ssid) <= 32 or not 1 <= len(password) <= 63 or b"\0" in ssid + password:
        raise ValueError("Expected a 1–32 byte SSID and 1–63 byte SAE password without NUL")
    if not re.fullmatch(r"01|[A-Z]{2}", country) or not 0 <= channel <= 13:
        raise ValueError("Invalid country code or channel")
    if country == "01" and channel > 11:
        raise ValueError("Supply the local country code for channels 12 and 13")
    port.dtr = False
    port.rts = True
    time.sleep(0.15)
    port.reset_input_buffer()
    port.rts = False
    deadline = time.monotonic() + 8
    while port.readline().strip() != b"W3 READY RAM 1":
        if time.monotonic() >= deadline:
            raise RuntimeError("Wrong test firmware or port. No credentials sent.")
    # Hex framing keeps terminal control characters out of the UART stream.
    # It offers no confidentiality. Use a trusted board and direct cable.
    data = bytes([channel, len(ssid), len(password)]) + ssid + password
    packet = country.encode("ascii") + data.hex().encode("ascii") + b"\n"
    for pos in range(0, len(packet), 48):
        chunk = packet[pos:pos + 48]
        if port.write(chunk) != len(chunk):
            raise RuntimeError("Incomplete serial write")
        port.flush()
        time.sleep(0.02)


def results(port):
    deadline = time.monotonic() + 95
    expected = [b"W3 LEASE 1", b"W3 REPLIES 1 10", b"W3 LEASE 2", b"W3 REPLIES 2 10", b"W3 PASS"]
    while time.monotonic() < deadline:
        line = port.readline().strip()
        if any(word in line for word in (b"Guru Meditation", b"assert failed", b"abort()",
                                         b"CORRUPT HEAP", b"watchdog got triggered", b"Rebooting...")):
            raise RuntimeError("The board reported a firmware fault")
        if not line.startswith(b"W3 "):
            continue
        failure = re.fullmatch(rb"W3 FAIL (\d{1,5})", line)
        if failure:
            raise RuntimeError(f"Station test failed, disconnect reason {int(failure[1])}")
        if line != expected.pop(0):
            raise RuntimeError("Unexpected station result or lost gateway pings")
        if not expected:
            print("PASS  Two WPA3 associations, DHCP, 20 gateway replies and Wi-Fi shutdown")
            return
        if line.startswith(b"W3 LEASE "):
            print(f"WPA3 and DHCP passed on connection {int(line[-1:])}", flush=True)
    raise RuntimeError("Timed out waiting for station results")


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="/dev/ttyUSB0")
    parser.add_argument("--country-code", default="01", help="local regulatory code")
    parser.add_argument("--channel", type=int, default=0, help="preferred channel")
    args = parser.parse_args()
    with warnings.catch_warnings():
        warnings.simplefilter("error", getpass.GetPassWarning)
        try:
            name = getpass.getpass("SSID (hidden): ").encode()
            password = getpass.getpass("SAE password (hidden): ").encode()
        except (getpass.GetPassWarning, EOFError):
            sys.exit("A terminal with hidden input is required")
    try:
        with serial.Serial(args.port, 115200, timeout=0.25, write_timeout=2, exclusive=True) as port:
            send_profile(port, name, password, args.country_code, args.channel)
            results(port)
    except (ValueError, RuntimeError, serial.SerialException) as e:
        sys.exit(str(e))


if __name__ == "__main__":
    main()
