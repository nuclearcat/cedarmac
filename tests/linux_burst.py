#!/usr/bin/env python3
"""Compare laptop-originated HT20 bursts on a private Linux AP with one ESP32 station."""
import argparse
from contextlib import ExitStack
import socket
import subprocess
import sys
import time

import dbus
import serial

from ht_echo import echo
from wifi_lab import STATION_LAN, wireless_ap
from wifi_pair import (Board, bluetooth_link, burst_delta, burst_snapshot, classic_ssh_host,
                       profiles, report_incident, start_burst_station)


def trial(station, sock, policy, count, history, link=None, channel=6):
    stock = station.name == "idf"
    station.command("M" if policy else "M0")
    time.sleep(1.25)
    if history:
        station.command("TRF")
    before = None if stock else burst_snapshot(station)
    if link:
        last = link.progress(station, None)
    lost = echo(sock, 6, count, extra_wait=1.024 if policy else 0)
    after = None if stock else burst_snapshot(station)
    if link:
        link.check_burst(station, None, last)
    if stock:
        station.command(f"TV{policy}")
        print(f"HT20 {'max' if policy else 'off'} {count - lost}/{count}, ESP-IDF", flush=True)
        return not lost
    if history:
        report_incident(station)
    if (after["policy"] != policy or after["effective"] != policy or
            after["channel"] != channel or after["secondary"]):
        raise RuntimeError("Policy or HT20 channel changed during a trial")
    delta = burst_delta(before, after)
    print(f"HT20 {'max' if policy else 'off'} {count - lost}/{count}, RX window {after['rx_ba_window']}, "
          + ", ".join(f"{k} {v}" for k, v in delta.items()) +
          f", peak wait {after['sta_wait_peak_us']} us", flush=True)
    return (not lost and delta["rx_ampdu"] > 0 and delta["tx_ba_acked"] > 0 and
            not delta["netif_drops"] and not delta["sta_drops"] and not delta["rx_nomem"] and
            (delta["naps"] > 0 and delta["buffered"] > 0 if policy else not delta["naps"]))


def run(station, interface, count, history=False, listen_interval=10, classic_ssh=None, channel=6):
    auth = profiles()
    station.boot()
    with ExitStack() as stack:
        stack.enter_context(wireless_ap(interface, b"link-5-" + auth[:8], auth[32:], sae=False,
                                        local_ip=True, channel=channel))
        start_burst_station(station, auth, listen_interval, channel)
        station.command("TL")
        station.command("s")
        station.command("C")
        station.command("U")
        link = None
        if classic_ssh:
            # The Linux AP sends only Wi-Fi traffic. Use a separate
            # Classic client so the station is the only shared radio.
            link = stack.enter_context(bluetooth_link("classic-burst", station, classic_ssh))
            link.start(station, None)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_ICMP) as sock:
            sock.bind((str(STATION_LAN[1]), 0))
            sock.connect((str(STATION_LAN[2]), 0))
            # Complete the full comparison even when some replies go missing.
            results = [trial(station, sock, policy, count, history, link, channel) for policy in (0, 2, 2, 0)]
        station.command("U")
        station.command("TK")
        station.command("D")
        station.command("Q")
        if link:
            link.continues(station, None)
    if not all(results):
        if station.name == "idf":
            raise RuntimeError("Missing traffic on ESP-IDF")
        raise RuntimeError("Missing traffic, aggregation or sleep evidence")
    print(f"PASS  {count * 4} laptop echoes on one HT20 association with sleep off and maximum")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    images = parser.add_mutually_exclusive_group()
    images.add_argument("--cedar", metavar="PORT", default="/dev/ttyUSB0",
                        help="CedarMAC station serial port (default /dev/ttyUSB0)")
    images.add_argument("--idf", metavar="PORT", help="stock ESP-IDF station serial port")
    parser.add_argument("--wifi-device", required=True, help="idle Linux NetworkManager Wi-Fi adapter")
    parser.add_argument("--count", default=120, type=int, help="requests per trial in six-request bursts")
    parser.add_argument("--listen-interval", type=int, choices=(8, 10), default=10,
                        help="station listen interval in beacons (default 10)")
    parser.add_argument("--channel", type=int, choices=(1, 6, 11), default=6,
                        help="Linux HT20 AP channel (default 6)")
    parser.add_argument("--classic-ssh", type=classic_ssh_host,
                        help="also check a Classic Bluetooth link to a separate Linux host")
    parser.add_argument("--history", action="store_true", help="freeze the station recorder on burst failures")
    args = parser.parse_args()
    if not 12 <= args.count <= 1200 or args.count % 6:
        parser.error("--count must be a multiple of 6 between 12 and 1200")
    if args.idf and args.history:
        parser.error("--history requires the CedarMAC station recorder")
    with serial.Serial(args.idf or args.cedar, 115200, timeout=0.25, exclusive=True) as port:
        station = Board(port, "idf" if args.idf else "cedar")
        try:
            run(station, args.wifi_device, args.count, args.history, args.listen_interval,
                args.classic_ssh, args.channel)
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
