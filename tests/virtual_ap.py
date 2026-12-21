#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check two WPA2 SoftAP networks on one ESP32 with a stock ESP32 and an optional Linux or OpenWrt client."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager, nullcontext
import ipaddress
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess
import sys
import time

from wifi_pair import Board, classic_ssh_host as ssh_host, profiles


def clients(ap):
    ap.port.write(b"VL\n")
    row = re.fullmatch(rb"BSS (\d+) (\d+)", ap.wait())
    if not row:
        raise RuntimeError("Missing client counts for the two BSSIDs")
    ap.result("VL")
    return tuple(map(int, row.groups()))


def expect(ap, first, second):
    until = time.monotonic() + 6
    while True:
        current = clients(ap)
        if current == (first, second):
            return
        if time.monotonic() > until:
            raise RuntimeError(f"Expected {first}/{second} clients, saw {current}")
        time.sleep(0.2)


def generations(ap):
    ap.port.write(b"VK\n")
    row = re.fullmatch(rb"GENERATIONS (\d+) (\d+) (\d+) (\d+)", ap.wait())
    if not row:
        raise RuntimeError("Missing association and group generation counters")
    ap.result("VK")
    return tuple(map(int, row.groups()))


def check_rekey(ap, station, client):
    initial = generations(ap)
    target = initial[:2] + tuple(n + 1 for n in initial[2:])
    start = time.monotonic()
    while time.monotonic() - start < 72:
        current = generations(ap)
        if current == target:
            unicast(station, client)
            station.command("V5")
            broadcasts(ap, station, 5, client)
            print("PASS  Both APs rotated group keys, same associations, ESP32 received 8/8 broadcasts", flush=True)
            return
        if current[:2] != initial[:2]:
            raise RuntimeError("Client reconnected during group renewal")
        time.sleep(1)
    raise RuntimeError(f"Group generation counters stalled at {current[2:]}, expected {target[2:]}")


def network(number):
    return ipaddress.ip_network(f"192.168.{number}.0/24")


class LocalClient:
    def __init__(self, device, number):
        self.device, self.number = device, number

    def ping(self):
        result = subprocess.run(["ping", "-nq", "-I", self.device, "-c", "5", "-W", "2",
                                 "-i", "0.3", str(network(self.number)[1])], capture_output=True,
                                timeout=10, env={**os.environ, "LC_ALL": "C"})
        if result.returncode or b"5 packets transmitted, 5 received" not in result.stdout:
            raise RuntimeError(f"Linux ping failed on subnet {self.number}")

    @contextmanager
    def receiving(self):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as listener:
            listener.bind(("", 40713))
            listener.settimeout(0.5)
            yield
            seen = set()
            end = time.monotonic() + 2
            while time.monotonic() < end:
                try:
                    data, (source, _) = listener.recvfrom(64)
                except socket.timeout:
                    break
                if len(data) == 6 and data.startswith(b"cedar") and data[5] < 8:
                    if source != str(network(self.number)[1]):
                        raise RuntimeError("Broadcast arrived on the wrong network")
                    seen.add(data[5])
            if len(seen) != 8:
                raise RuntimeError(f"Linux received {len(seen)}/8 broadcasts on subnet {self.number}")


@contextmanager
def second_client(args, mac, number, auth):
    if args.openwrt_ssh:
        from openwrt_client import openwrt_client
        with openwrt_client(args.openwrt_ssh, args.openwrt_phy, mac, number, auth, args.channel) as client:
            yield client
    elif args.wifi_device:
        from wifi_lab import wireless_client
        key = auth[8:32] if number == 4 else auth[32:]
        with wireless_client(args.wifi_device, f"link-{number}-".encode() + auth[:8], key,
                             network=network(number), channel=args.channel, timeout=60):
            yield LocalClient(args.wifi_device, number)
    else:
        yield None


def unicast(station, client):
    if client:
        with ThreadPoolExecutor(max_workers=1) as pool:
            other = pool.submit(client.ping)
            station.command("U")
            other.result()
    else:
        station.command("U")


def broadcasts(ap, station, number, client, *, same=False):
    op = "TG" if number == 4 else "TG5"
    with client.receiving() if client else nullcontext():
        station.port.write(op.encode() + b"\n")
        time.sleep(0.25)
        ap.command(op)
        if station.wait() != b"GROUP 8":
            raise RuntimeError(f"Missing ESP32 broadcasts on subnet {number}")
        station.result(op)
        if client and not same:
            ap.command("TG" if number == 5 else "TG5")


def run(ap, station, args):
    channel = args.channel
    # Reuse one temporary station address across reconnects on either SSID.
    mac = "02:" + secrets.token_bytes(5).hex(":") if args.openwrt_ssh else None
    auth = profiles()
    ap.boot()
    if channel != 6:
        ap.command(f"HC{channel}")
    ap.command("J", auth)
    for number in (5, 4):
        if number == 4:
            ap.command("VR")  # Restart both networks from the same RAM profiles.
        expect(ap, 0, 0)
        station.boot()
        if channel != 6:
            station.command(f"HC{channel}")
        station.command("8" if number == 5 else "S", auth)
        station.port.write(b"VS\n")
        row = re.fullmatch(rb"BEACONS (\d+) (\d+) (\d+) (\d+) (\d+)", station.wait())
        if not row:
            raise RuntimeError("The stock peer could not measure both test BSSIDs")
        primary, other, aligned, spaced, clocked = map(int, row.groups())
        print(f"Channel {channel}, {primary}/{other} beacons, {clocked}/31 alternating clock offsets "
              f"within 1 ms, {aligned}/32 beacons within 4 ms of target, "
              f"{spaced}/31 gaps within 4 ms of 51.2 ms", flush=True)
        station.result("VS")
        if args.strict_timing and (aligned < 28 or spaced < 24):
            raise RuntimeError("Missed quiet-channel timing thresholds")
        station.command("C")
        lone = (int(number == 4), int(number == 5))
        expect(ap, *lone)
        with second_client(args, mac, 9 - number, auth) as client:
            if client:
                expect(ap, 1, 1)
            unicast(station, client)
            station.command(f"V{number}")  # Own DHCP network, no echo from the other gateway.
            broadcasts(ap, station, number, client)
            unicast(station, client)
            if number == 5:
                if args.rekey:
                    check_rekey(ap, station, client)
                ap.command("VD")
                station.command("X")  # Wait for the peer's disconnect event before reconnecting.
                expect(ap, int(bool(client)), 0)
                if client:
                    client.ping()
                station.command("C")
                if client:
                    expect(ap, 1, 1)
                unicast(station, client)
        expect(ap, *lone)
        for i in range(1, args.joins):
            with second_client(args, mac, 9 - number, auth) as client:
                expect(ap, 1, 1)
                unicast(station, client)
            expect(ap, *lone)
            station.command("U")
            print(f"Client join {i + 1}/{args.joins} on subnet {9 - number} passed", flush=True)
        if number == 5 and args.second_pair:
            # Exercise a second IF0 client in a slot borrowed from the AP pool.
            with second_client(args, mac, number, auth) as client:
                expect(ap, 0, 2)
                unicast(station, client)
                broadcasts(ap, station, number, client, same=True)
            expect(ap, 0, 1)
            print("PASS  Two WPA2 clients on the second BSSID, simultaneous ping and 8/8 ESP32 broadcasts",
                  flush=True)
        station.command("U")
        station.command("D")
        expect(ap, 0, 0)
        station.command("Q")
        ap.command("Q")
        peer = "OpenWrt" if args.openwrt_ssh else "Linux" if args.wifi_device else None
        other = f", {peer} on {9 - number}" if peer else ""
        print(f"PASS  Channel {channel}, both BSSIDs, ESP32 on {number}{other}, DHCP, "
              "gateway isolation, unicast and 8/8 ESP32 broadcasts", flush=True)
    ap.command("V0")
    ap.command("A", auth)
    ap.command("Q")
    print("PASS  Dual AP restart, virtual profile removal and primary-only startup", flush=True)


def options(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cedar", required=True)
    parser.add_argument("--reference", required=True)
    extra = parser.add_mutually_exclusive_group()
    extra.add_argument("--wifi-device", help="idle NetworkManager Wi-Fi interface for simultaneous clients")
    extra.add_argument("--openwrt-ssh", type=ssh_host, help="SSH login for a temporary OpenWrt station")
    parser.add_argument("--openwrt-phy", help="OpenWrt radio already running an AP on the test channel")
    parser.add_argument("--joins", type=int, default=1, help="second client joins per network, 1 to 20")
    parser.add_argument("--rekey", action="store_true",
                        help="keep both clients connected through a 60-second group renewal (requires AP stats)")
    parser.add_argument("--second-pair", action="store_true",
                        help="also join both clients to the second BSSID together")
    parser.add_argument("--strict-timing", action="store_true",
                        help="require 28/32 timely beacons and 24/31 timely gaps on a quiet channel")
    parser.add_argument("--channel", type=int, choices=(1, 6, 11), default=6)
    args = parser.parse_args(argv)
    if Path(args.cedar).resolve() == Path(args.reference).resolve():
        parser.error("choose two distinct serial ports")
    if bool(args.openwrt_ssh) != bool(args.openwrt_phy):
        parser.error("supply both --openwrt-ssh and --openwrt-phy")
    if args.openwrt_phy is not None and not re.fullmatch(r"phy[0-9]{1,2}", args.openwrt_phy):
        parser.error("expected an OpenWrt radio name such as phy1")
    if not 1 <= args.joins <= 20:
        parser.error("--joins must be between 1 and 20")
    if (args.rekey or args.second_pair or args.joins > 1) and not (args.wifi_device or args.openwrt_ssh):
        parser.error("a second client requires --wifi-device or --openwrt-ssh")
    return args


def main():
    import serial
    args = options()
    if args.wifi_device:
        from wifi_lab import check_routes
        for n in (4, 5):
            check_routes(network(n))
    with (serial.Serial(args.cedar, 115200, timeout=0.25, exclusive=True) as first,
          serial.Serial(args.reference, 115200, timeout=0.25, exclusive=True) as second):
        ap, station = Board(first, "cedar"), Board(second, "idf")
        try:
            run(ap, station, args)
        finally:
            for board in (ap, station):
                if board.ready:
                    board.port.rts = True
            time.sleep(0.15)
            for board in (ap, station):
                if board.ready:
                    board.port.rts = False


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as error:
        sys.exit(str(error))
