#!/usr/bin/env python3
"""Exercise a CedarMAC SoftAP with a stock ESP32 and a spare Linux Wi-Fi adapter."""
import argparse
from contextlib import contextmanager
import ipaddress
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import time

import dbus
import serial

from wifi_pair import Board, group_delivery, member_snapshot, profiles

NM = "org.freedesktop.NetworkManager"
NETWORK = ipaddress.ip_network("192.168.4.0/24")


def routes():
    table = subprocess.check_output(["ip", "-j", "-4", "route", "show"])
    return json.loads(table)


def check_routes():
    for route in routes():
        dest = route.get("dst", "default")
        if dest != "default" and ipaddress.ip_network(dest, strict=False).overlaps(NETWORK):
            raise RuntimeError(f"The test subnet {NETWORK} is already in use")


def wait_until(check, timeout, message):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if check():
            return
        time.sleep(0.25)
    raise RuntimeError(message)


@contextmanager
def wireless_client(interface, ssid, password):
    """Activate only a disconnected Wi-Fi device, without saving the profile."""
    check_routes()
    bus = dbus.SystemBus(private=True)
    manager = dbus.Interface(bus.get_object(NM, "/org/freedesktop/NetworkManager"), NM)
    device = manager.GetDeviceByIpIface(interface)
    props = dbus.Interface(bus.get_object(NM, device), dbus.PROPERTIES_IFACE)

    def state():
        return props.Get(NM + ".Device", "State")

    active = None
    try:
        if props.Get(NM + ".Device", "DeviceType") != 2 or state() != 30:
            raise RuntimeError("Choose an idle, disconnected NetworkManager Wi-Fi interface")
        settings = dbus.Dictionary({
            "connection": {"id": "CedarMAC temporary client", "type": "802-11-wireless",
                           "autoconnect": False, "interface-name": interface},
            "802-11-wireless": {"ssid": dbus.ByteArray(ssid), "mode": "infrastructure",
                                "band": "bg", "hidden": True, "powersave": dbus.UInt32(2),
                                "security": "802-11-wireless-security"},
            "802-11-wireless-security": {"key-mgmt": "wpa-psk", "psk": password.decode("ascii")},
            "ipv4": {"method": "auto", "never-default": True, "ignore-auto-dns": True,
                     "ignore-auto-routes": True},
            "ipv6": {"method": "disabled"},
        }, signature="sa{sv}")
        # A private D-Bus connection owns the volatile activation even if
        # the script is interrupted before its normal disconnect.
        _, active, _ = manager.AddAndActivateConnection2(
            settings, device, dbus.ObjectPath("/"),
            dbus.Dictionary({"persist": "volatile", "bind-activation": "dbus-client"}, signature="sv"))
        wait_until(lambda: state() == 100, 32, "Linux Wi-Fi client failed to associate or get DHCP")
        if not any(r.get("dev") == interface and r.get("dst") == str(NETWORK) for r in routes()):
            raise RuntimeError("Linux did not obtain the test subnet")
        yield
    finally:
        try:
            if active:
                manager.DeactivateConnection(active)
                wait_until(lambda: state() == 30, 10, "Temporary interface has not disconnected")
        finally:
            bus.close()


def ping(interface, address, expect=True):
    if address not in NETWORK or address in (NETWORK.network_address, NETWORK.broadcast_address):
        raise RuntimeError("Unexpected test address")
    result = subprocess.run(["ping", "-n", "-q", "-I", interface, "-c", "3", "-W", "2",
                             "-i", "0.5", str(address)], capture_output=True, timeout=9,
                            env={**os.environ, "LC_ALL": "C"})
    count = re.search(rb"3 packets transmitted, (\d+) received", result.stdout)
    if result.returncode not in (0, 1) or not count or int(count[1]) != (3 if expect else 0):
        raise RuntimeError(f"Unexpected ping delivery {result.stdout.splitlines()[-2:]!r}, expected reachability {expect}")


def run(ap, station, interface, relay):
    ap.boot()
    station.boot()
    auth = profiles()
    ap.command("K8")  # Two pairwise AP slots and eight reserved ESP-NOW slots.
    ap.command("r" if relay else "a", auth)
    station.command("m", auth)
    station.command("C")
    ap.command("L")
    station.command("U")
    last = station.measure(b"TI", b"HOST")
    station.result("TI")
    if not 2 <= last <= 254:
        raise RuntimeError("Unexpected DHCP host number")
    original = member_snapshot(ap)
    if original["clients"] != 1 or not original["association"] or not original["generation"]:
        raise RuntimeError("Initial client has no delivery state")

    def members(count, generation):
        sample = member_snapshot(ap)
        return (sample["association"] == original["association"] and sample["clients"] == count and
                sample["generation"] == generation)

    for cycle in range(2):
        generation = original["generation"] + cycle
        with wireless_client(interface, b"link-4-" + auth[:8], auth[8:32]):
            wait_until(lambda: members(2, generation), 6, "Failed to occupy both AP slots")
            ping(interface, NETWORK[1])
            ping(interface, NETWORK[last], relay)
            before = member_snapshot(ap)
            station.command("M")
            wait_until(lambda: member_snapshot(ap)["asleep"], 4, "Missing client power-save transition")
            ap.command("PT")
            sample = member_snapshot(ap)
            if (not members(2, generation) or sample["drops"] or
                    sample["acked"] - before["acked"] < 5 or
                    sample["buffered"] <= before["buffered"] or sample["tim"] <= before["tim"]):
                raise RuntimeError("Failed buffered delivery with two clients")
            ping(interface, NETWORK[1])
        wait_until(lambda: members(1, generation + 1), 8, "Missing departure or group key change")
        station.command("M0")
        station.command("U")
        delivered = group_delivery(ap, station)
        if delivered != 8 or not members(1, generation + 1):
            raise RuntimeError(f"After departure the retained client received {delivered}/8 broadcasts")
        print(f"PASS  {'forwarding' if relay else 'isolation'}, cycle {cycle + 1}, "
              f"both slots, sleep delivery, group generation {generation + 1}, "
              "8/8 broadcasts after departure, same association", flush=True)
    station.command("D")
    ap.command("E")
    ap.command("Q")
    station.command("Q")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cedar", required=True)
    parser.add_argument("--reference", required=True)
    parser.add_argument("--wifi-device", required=True, help="idle NetworkManager Wi-Fi interface")
    parser.add_argument("--policy", choices=("isolation", "forwarding", "both"), default="both")
    args = parser.parse_args()
    if Path(args.cedar).resolve() == Path(args.reference).resolve():
        parser.error("choose two distinct serial ports")
    check_routes()
    with (serial.Serial(args.cedar, 115200, timeout=0.25, exclusive=True) as first,
          serial.Serial(args.reference, 115200, timeout=0.25, exclusive=True) as second):
        ap, station = Board(first, "cedar"), Board(second, "idf")
        try:
            for policy in ("isolation", "forwarding"):
                if args.policy in (policy, "both"):
                    run(ap, station, args.wifi_device, policy == "forwarding")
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
    except (RuntimeError, OSError, subprocess.SubprocessError, dbus.DBusException) as error:
        sys.exit(str(error))
