"""Temporary NetworkManager connections on an unused Wi-Fi adapter for paired tests."""
from contextlib import contextmanager
import ipaddress
import json
import subprocess
import time

import dbus

NM = "org.freedesktop.NetworkManager"
NETWORK = ipaddress.ip_network("192.168.4.0/24")
STATION_LAN = ipaddress.ip_network("192.168.5.0/24")


def routes():
    table = subprocess.check_output(["ip", "-j", "-4", "route", "show"])
    return json.loads(table)


def check_routes(network=NETWORK):
    for route in routes():
        dest = route.get("dst", "default")
        if dest != "default" and ipaddress.ip_network(dest, strict=False).overlaps(network):
            raise RuntimeError(f"The test subnet {network} is already in use")


def wait_until(check, timeout, message):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if check():
            return
        time.sleep(0.25)
    raise RuntimeError(message)


def wireless_client(interface, ssid, password, *, network=NETWORK, channel=6, timeout=32):
    check_routes(network)
    return _wireless(interface, ssid, password, None, network, channel, timeout)


def wireless_ap(interface, ssid, password, *, sae, local_ip=False, channel=6):
    """Advertise a test AP without bridging, DHCP or connection sharing."""
    if local_ip:
        check_routes(STATION_LAN)
    return _wireless(interface, ssid, password, "sae" if sae else "wpa-psk",
                     STATION_LAN if local_ip else None, channel)


@contextmanager
def _wireless(interface, ssid, password, ap, network, channel=6, timeout=32):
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
        # Pin the channel even if NetworkManager has a stale entry for this radio.
        wifi = {"ssid": dbus.ByteArray(ssid), "band": "bg", "channel": dbus.UInt32(channel),
                "security": "802-11-wireless-security"}
        auth = {"key-mgmt": "wpa-psk", "psk": password.decode("ascii")}
        if ap:
            wifi["mode"] = "ap"
            # Prevent NetworkManager from upgrading the WPA2 fixture to transition mode.
            auth.update({"key-mgmt": ap, "pmf": dbus.Int32(3 if ap == "sae" else 1),
                         "proto": ["rsn"], "pairwise": ["ccmp"], "group": ["ccmp"]})
            ipv4 = {"method": "disabled"}
            if network:
                addr = {"address": str(network[1]), "prefix": dbus.UInt32(network.prefixlen)}
                ipv4 = {"method": "manual", "never-default": True,
                        "address-data": dbus.Array([addr], signature="a{sv}")}
        else:
            wifi.update({"mode": "infrastructure", "hidden": True, "powersave": dbus.UInt32(2)})
            ipv4 = {"method": "auto", "never-default": True, "ignore-auto-dns": True,
                    "ignore-auto-routes": True}
        settings = dbus.Dictionary({
            "connection": {"id": "CedarMAC temporary AP" if ap else "CedarMAC temporary client",
                           "type": "802-11-wireless", "autoconnect": False, "interface-name": interface},
            "802-11-wireless": wifi,
            "802-11-wireless-security": auth,
            "ipv4": ipv4,
            "ipv6": {"method": "disabled"},
        }, signature="sa{sv}")
        # A private D-Bus connection owns the volatile activation even if
        # the script is interrupted before its normal disconnect.
        _, active, _ = manager.AddAndActivateConnection2(
            settings, device, dbus.ObjectPath("/"),
            dbus.Dictionary({"persist": "volatile", "bind-activation": "dbus-client"}, signature="sv"))
        # Report the failing step without including the profile or its SSID.
        end = time.monotonic() + timeout
        while True:
            status, reason = props.Get(NM + ".Device", "StateReason")
            if status == 100:
                break
            if status == 120 or time.monotonic() >= end:
                raise RuntimeError(f"Temporary Wi-Fi activation failed (device state {status}, reason {reason})")
            time.sleep(0.1)
        if network and not any(r.get("dev") == interface and r.get("dst") == str(network) for r in routes()):
            raise RuntimeError("Linux did not obtain the test subnet")
        yield
    finally:
        try:
            if active:
                try:
                    manager.DeactivateConnection(active)
                except dbus.DBusException as error:
                    # A failed activation can already be gone. Preserve
                    # the original failure and leave other profiles alone.
                    if error.get_dbus_name() != NM + ".ConnectionNotActive":
                        raise
                else:
                    wait_until(lambda: state() == 30, 10, "Temporary interface has not disconnected")
        finally:
            bus.close()
