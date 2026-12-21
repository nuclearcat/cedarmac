#!/usr/bin/env python3
"""Measure HT20 traffic on an ESP32 board with a temporary Linux AP or an existing private WPA2 AP."""
import argparse
from contextlib import ExitStack
import csv
import getpass
from ipaddress import IPv4Address, IPv4Network
import re
import socket
import subprocess
import sys
import time
import warnings

import dbus
import serial

from ht_echo import echo
from serial_test import MIN_PROBE_GAP, PROBE_COUNT
from wifi_lab import STATION_LAN, wireless_ap
from wifi_pair import (Board, CommandFailure, bluetooth_link, burst_count, burst_delta, burst_report,
                       burst_snapshot, classic_ssh_host, profiles, report_incident, start_burst_station)

ESP_ERR_TIMEOUT = 0x107


def private_profile():
    with warnings.catch_warnings():
        warnings.simplefilter("error", getpass.GetPassWarning)
        try:
            ssid = getpass.getpass("SSID (hidden): ").encode()
            bssid = getpass.getpass("AP MAC, colon separated (hidden): ")
            password = getpass.getpass("WPA2 passphrase or hex key (hidden): ").encode()
        except (getpass.GetPassWarning, EOFError, UnicodeError):
            raise RuntimeError("A terminal with hidden input is required") from None
    if not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}", bssid):
        raise RuntimeError("Expected a six-byte AP MAC")
    return ssid, bytes.fromhex(bssid.replace(":", "")), password


def start_external(station, ssid, bssid, password, channel, listen_interval):
    if (not 1 <= len(ssid) <= 32 or b"\0" in ssid or
            len(bssid) != 6 or not any(bssid) or bssid[0] & 1 or
            not re.fullmatch(rb"[ -~]{8,63}|[0-9a-fA-F]{64}", password) or
            channel not in (1, 6, 11) or not 1 <= listen_interval <= 10):
        raise RuntimeError("Invalid WPA2 HT20 profile")
    # Only this opt-in image accepts an existing profile. Hex keeps control
    # characters off the wire. Use a trusted board and a direct USB cable.
    station.boot(external=True)
    data = bytes((channel, listen_interval, len(ssid))) + bssid + ssid + password
    packet = b"!" + data.hex().encode() + b"\n"
    for pos in range(0, len(packet), 48):
        chunk = packet[pos:pos + 48]
        if station.port.write(chunk) != len(chunk):
            raise RuntimeError("Incomplete serial write")
        station.port.flush()
        time.sleep(0.02)
    station.result("external profile")


def lease(station):
    station.port.write(b"HI\n")
    station.port.flush()
    match = re.fullmatch(rb"LEASE (\d{1,10}) (-?\d{1,3}) ([0-9a-f]{12})", station.wait())
    if not match or int(match[1]) > 0xffffffff:
        raise RuntimeError("Missing station DHCP lease or wrong AP")
    station.result("HI")
    address = IPv4Address(int(match[1]))
    if not any(address in IPv4Network(net) for net in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")):
        raise RuntimeError("Expected a private LAN address")
    print(f"HT20 association and DHCP, station RSSI {int(match[2])} dBm", flush=True)
    return address, bytes.fromhex(match[3].decode())


def gateway(station, external):
    try:
        station.command("U")
    except CommandFailure as error:
        # A short gateway ping on the existing LAN is a failed test, but
        # the wired sender can still measure all four downlink trials.
        if not external or error.code != ESP_ERR_TIMEOUT or error.reason or not 0 < error.replies < 5:
            raise
        station.command("TK")
        print(f"FAIL  Gateway returned {error.replies}/5 replies on the original lease", flush=True)
        return False
    return True


def trial(station, sock, policy, count, history, link=None, channel=6, *,
          spaced=False, burst_size=6, wake_check=False, timings=None):
    stock = station.name == "idf"
    station.command("M" if policy else "M0")
    time.sleep(1.25)
    if history:
        station.command("TRF")
    before = None if stock else burst_snapshot(station)
    if link:
        last = link.progress(station, None)
    if wake_check and policy:
        station.command("TWK")
    # Space single probes beyond a ten-beacon nap at 100 TU. They need
    # buffered delivery during sleep but need not form aggregates.
    # Any loss fails the comparison. Collect the counters even when a
    # missing packet was the only sample of its size in this trial.
    lost = echo(sock, 1 if spaced else burst_size, count, interval=MIN_PROBE_GAP if spaced else None,
                extra_wait=1.024 if policy else 0, require_all_sizes=False, timings=timings)
    after = None if stock else burst_snapshot(station)
    if wake_check and policy:
        delay = station.measure(b"TWD", b"WAKE")
        station.result("TWD")
        print(f"Buffered wake retry after {delay} us" if delay else "No buffered wake retry observed", flush=True)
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
    retry_ok = True
    if wake_check and policy:
        retry_ok = 10_000 <= delay < 100_000
        if "tim_retries" in delta:
            retry_ok &= delta.get("wake_failed", 0) >= delta["tim_retries"] >= 1
        if not retry_ok:
            print("FAIL  Expected a buffered wake retry from 10 ms to under 100 ms", flush=True)
    print(f"HT20 {'max' if policy else 'off'} {count - lost}/{count}, RX window {after['rx_ba_window']}, "
          + burst_report(before, after, delta), flush=True)
    return (not lost and retry_ok and (spaced or (delta["rx_ampdu"] > 0 and delta["tx_ba_acked"] > 0)) and
            not delta["netif_drops"] and not delta["sta_drops"] and not delta["rx_nomem"] and
            (delta["naps"] > 0 and delta["buffered"] > 0 if policy else not delta["naps"]))


def run(station, interface, count, history=False, listen_interval=10, classic_ssh=None, channel=6, *,
        spaced=False, burst_size=6, wake_check=False, timing_path=None):
    if wake_check and (station.name != "cedar" or interface is not None):
        raise RuntimeError("--wake-check requires --cedar and --external-ap")
    if spaced:
        count = PROBE_COUNT
    else:
        print(f"HT20 bursts of {burst_size} at 60 requests per second", flush=True)
    with ExitStack() as stack:
        if timing_path is not None:
            output = stack.enter_context(open(timing_path, "x", newline="", encoding="ascii"))
            writer = csv.writer(output, lineterminator="\n")
            writer.writerow(("trial", "sleep", "sequence", "position", "payload_bytes", "sent_us", "received_us"))
        if interface is None:
            start_external(station, *private_profile(), channel, listen_interval)
        else:
            auth = profiles()
            station.boot()
            stack.enter_context(wireless_ap(interface, b"link-5-" + auth[:8], auth[32:], sae=False,
                                            local_ip=True, channel=channel))
            start_burst_station(station, auth, listen_interval, channel)
            station.command("TL")
        station.command("s")
        station.command("C")
        target = lease(station)[0] if interface is None else STATION_LAN[2]
        initial = gateway(station, interface is None)
        link = None
        if classic_ssh:
            # The Linux AP sends only Wi-Fi traffic. Use a separate
            # Classic client so the station is the only shared radio.
            link = stack.enter_context(bluetooth_link("classic-burst", station, classic_ssh))
            link.start(station, None)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_ICMP) as sock:
            if interface is None:
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_DONTROUTE, 1)
            else:
                sock.bind((str(STATION_LAN[1]), 0))
            sock.connect((str(target), 0))
            # Complete the full comparison even when some replies go missing.
            results = []
            for number, policy in enumerate((0, 2, 2, 0), 1):
                timings = [] if timing_path is not None else None
                results.append(trial(station, sock, policy, count, history, link, channel,
                                     spaced=spaced, burst_size=burst_size, wake_check=wake_check, timings=timings))
                if timings is not None:
                    writer.writerows((number, "max" if policy else "off", *row) for row in timings)
                    output.flush()
        final = gateway(station, interface is None)
        station.command("TK")
        station.command("D")
        station.command("Q")
        if link:
            link.continues(station, None)
    if not initial or not final or not all(results):
        if station.name == "idf":
            raise RuntimeError("Missing traffic on ESP-IDF")
        if wake_check:
            raise RuntimeError("Missing traffic, sleep evidence or timely wake retry")
        if spaced:
            raise RuntimeError("Missing traffic or sleep evidence")
        raise RuntimeError("Missing traffic, aggregation or sleep evidence")
    print(f"PASS  {count * 4} laptop echoes on one HT20 association with sleep off and maximum")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    images = parser.add_mutually_exclusive_group()
    images.add_argument("--cedar", metavar="PORT", default="/dev/ttyUSB0",
                        help="CedarMAC station serial port (default /dev/ttyUSB0)")
    images.add_argument("--idf", metavar="PORT", help="stock ESP-IDF station serial port")
    ap = parser.add_mutually_exclusive_group(required=True)
    ap.add_argument("--wifi-device", help="idle Linux NetworkManager Wi-Fi adapter")
    ap.add_argument("--external-ap", action="store_true",
                    help="use an existing WPA2 AP and DHCP on the local LAN with the private USB test image")
    traffic = parser.add_mutually_exclusive_group()
    traffic.add_argument("--count", default=120, type=int,
                         help="requests per trial, from 12 to 1200 in whole bursts (default 120)")
    traffic.add_argument("--spaced", action="store_true",
                         help="send ten individual requests 1.15 seconds apart per trial")
    parser.add_argument("--burst-size", type=int, choices=(3, 4, 6, 12),
                        help="requests per burst at 60 per second (default 6), must divide --count")
    parser.add_argument("--listen-interval", type=int, choices=range(1, 11), default=10,
                        help="listen interval in beacons, 1–10 for an existing AP or 8 and 10 for Linux (default 10)")
    parser.add_argument("--channel", type=int, choices=(1, 6, 11), default=6,
                        help="HT20 AP channel (default 6)")
    parser.add_argument("--classic-ssh", type=classic_ssh_host,
                        help="also check a Classic Bluetooth link to a separate Linux host")
    parser.add_argument("--history", action="store_true", help="freeze the station recorder on burst failures")
    parser.add_argument("--timings", metavar="CSV", help="save per-request send and reply times to a new file")
    parser.add_argument("--wake-check", action="store_true",
                        help="have the ESP32 withhold one wake notification per maximum sleep trial with the external AP")
    args = parser.parse_args()
    if args.spaced and args.burst_size is not None:
        parser.error("--spaced and --burst-size cannot be combined")
    size = args.burst_size or 6
    try:
        count = burst_count(args.count, size)
    except argparse.ArgumentTypeError as error:
        parser.error(f"--count {error}")
    if not args.external_ap and args.listen_interval not in (8, 10):
        parser.error("--wifi-device supports listen intervals of 8 and 10 beacons")
    if args.idf and args.history:
        parser.error("--history requires the CedarMAC station recorder")
    if args.wake_check and (args.idf or not args.external_ap):
        parser.error("--wake-check requires --cedar and --external-ap")
    with serial.Serial(args.idf or args.cedar, 115200, timeout=0.25, write_timeout=2, exclusive=True) as port:
        station = Board(port, "idf" if args.idf else "cedar")
        try:
            run(station, args.wifi_device, count, args.history, args.listen_interval,
                args.classic_ssh, args.channel, spaced=args.spaced, burst_size=size, wake_check=args.wake_check,
                timing_path=args.timings)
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
