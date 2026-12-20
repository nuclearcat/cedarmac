#!/usr/bin/env python3
"""Compare laptop-originated HT20 bursts on a private Linux AP with one ESP32 station."""
import argparse
import socket
import subprocess
import sys
import time

import dbus
import serial

from ht_echo import echo
from wifi_lab import STATION_LAN, wireless_ap
from wifi_pair import Board, burst_snapshot, profiles


def trial(station, sock, policy, count):
    station.command("M" if policy else "M0")
    time.sleep(1.25)
    before = burst_snapshot(station)
    lost = echo(sock, 6, count, extra_wait=1.024 if policy else 0)
    after = burst_snapshot(station)
    if (after["policy"] != policy or after["effective"] != policy or
            after["channel"] != 6 or after["secondary"]):
        raise RuntimeError("Policy or HT20 channel changed during a trial")
    keys = ("delivered", "rx_ampdu", "netif_drops", "rx_skipped", "rx_nomem", "sta_tx",
            "ht_acked", "tx_ba_acked", "sta_failed", "sta_waits", "sta_drops", "buffered", "naps",
            "sta_wait_timeouts", "sta_nomem", "netif_nomem", "sta_retries", "collisions", "timeouts")
    # Keep the same traffic source usable with the original test image.
    keys += tuple(k for k in ("rx_skip_bar", "rx_skip_timeout") if k in before and k in after)
    delta = {key: after[key] - before[key] for key in keys}
    print(f"HT20 {'max' if policy else 'off'} {count - lost}/{count}, RX window {after['rx_ba_window']}, "
          + ", ".join(f"{k} {v}" for k, v in delta.items()) +
          f", peak wait {after['sta_wait_peak_us']} us", flush=True)
    return (not lost and delta["rx_ampdu"] > 0 and delta["tx_ba_acked"] > 0 and
            not delta["netif_drops"] and not delta["sta_drops"] and not delta["rx_nomem"] and
            (delta["naps"] > 0 and delta["buffered"] > 0 if policy else not delta["naps"]))


def run(station, interface, count):
    auth = profiles()
    station.boot()
    with wireless_ap(interface, b"link-5-" + auth[:8], auth[32:], sae=False, local_ip=True):
        station.command("T", auth)
        station.command("TL")
        station.command("s")
        station.command("C")
        station.command("U")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_ICMP) as sock:
            sock.bind((str(STATION_LAN[1]), 0))
            sock.connect((str(STATION_LAN[2]), 0))
            # Complete the full comparison even when some replies go missing.
            results = [trial(station, sock, policy, count) for policy in (0, 2, 2, 0)]
        station.command("U")
        station.command("TK")
        station.command("D")
        station.command("Q")
    if not all(results):
        raise RuntimeError("Missing traffic, aggregation or sleep evidence")
    print(f"PASS  {count * 4} laptop echoes on one HT20 association with sleep off and maximum")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cedar", default="/dev/ttyUSB0")
    parser.add_argument("--wifi-device", required=True, help="idle Linux NetworkManager Wi-Fi adapter")
    parser.add_argument("--count", default=120, type=int, help="requests per trial in six-request bursts")
    args = parser.parse_args()
    if not 12 <= args.count <= 1200 or args.count % 6:
        parser.error("--count must be a multiple of 6 between 12 and 1200")
    with serial.Serial(args.cedar, 115200, timeout=0.25, exclusive=True) as port:
        station = Board(port, "cedar")
        try:
            run(station, args.wifi_device, args.count)
        finally:
            if station.ready:
                port.rts = True
                time.sleep(0.15)
                port.rts = False


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, subprocess.SubprocessError, dbus.DBusException) as error:
        sys.exit(str(error))
