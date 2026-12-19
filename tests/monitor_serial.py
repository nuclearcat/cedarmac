#!/usr/bin/env python3
"""Verify the default passive receiver without printing captured data or serial logs."""
import argparse
import re
import sys

from serial_lines import lines


def verify(stream):
    boot = False
    first = None
    for line in stream:
        if any(marker in line for marker in (
                "Guru Meditation", "ESP_ERROR_CHECK failed", "assert failed", "Rebooting...",
                "abort() was called", "DMA error flags", "watchdog got triggered", "Brownout",
                "cedarmac: ESP32 station", "cedarmac-ap:", "wifi-test: DHCP address")):
            raise RuntimeError("unexpected network startup or board fault")
        if "wifi-test: CedarMAC for ESP32" in line:
            if boot:
                raise RuntimeError("monitor restarted")
            boot = True
        report = re.search(r"wifi-test: Monitor counts mgmt (\d+), ctrl (\d+), data (\d+), misc (\d+)", line)
        if not boot or not report:
            continue
        mgmt, ctrl, data, misc = map(int, report.groups())
        if ctrl or misc:
            raise RuntimeError("default filter delivered an unexpected packet type")
        if first is not None:
            if mgmt < first[0] or data < first[1]:
                raise RuntimeError("counter moved backwards")
            if mgmt + data > sum(first):
                return mgmt, data
        first = (mgmt, data)
    raise RuntimeError("need a fresh boot and two increasing reports on an active channel")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-p", "--port", default="/dev/ttyUSB0")
    parser.add_argument("--log", help="check a saved log without resetting the board")
    parser.add_argument("--timeout", type=float, default=30)
    args = parser.parse_args()
    if not 0 < args.timeout <= 3600:
        parser.error("use a timeout between 0 and 3600 seconds")
    with lines(args) as stream:
        mgmt, data = verify(stream)
    print(f"PASS  Monitor counted {mgmt} management and {data} data frames")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, ValueError, OSError) as error:
        sys.exit(f"FAIL  {error}")
