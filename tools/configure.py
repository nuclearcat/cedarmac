#!/usr/bin/env python3
"""Configure a Personal network locally. Never put a password on the command line."""
import argparse
import getpass
import hashlib
import os
from pathlib import Path
import re
import tempfile
from typing import NamedTuple
import warnings

LOCAL = Path(__file__).resolve().parents[1] / "wifi.local.h"
AP_LOCAL = LOCAL.with_name("softap.local.h")
DUAL_LOCAL = LOCAL.with_name("dual-softap.local.h")
MAX_NETWORKS = 4
NOTICE = "// Private network key. Do not commit or distribute.\n"


class Network(NamedTuple):
    ssid: bytes
    channel: int
    security: str
    pmk: bytes

    def escaped(self):
        return "".join(f"\\x{b:02x}" for b in self.ssid)

    def values(self):
        return ", ".join(f"0x{b:02x}" for b in self.pmk)


def render(networks, softap=False):
    first = networks[0]
    if softap:
        if len(networks) == 2:
            second = networks[1]
            return (NOTICE + f"#define SOFTAP_CHANNEL {first.channel}\n"
                    f'#define PRIMARY_SSID "{first.escaped()}"\n'
                    f'#define PRIMARY_PSK "{first.pmk.hex()}"\n'
                    f'#define SECOND_SSID "{second.escaped()}"\n'
                    f'#define SECOND_PSK "{second.pmk.hex()}"\n')
        return (NOTICE + f'#define SOFTAP_SSID "{first.escaped()}"\n'
                f"#define SOFTAP_CHANNEL {first.channel}\n"
                f"static const uint8_t softap_pmk[32] = {{{first.values()}}};\n")
    header = (NOTICE + f'#define TEST_SSID "{first.escaped()}"\n'
              f"#define TEST_CHANNEL {first.channel}\n"
              f"#define TEST_SECURITY PERSONAL_{first.security}\n"
              f"static const uint8_t network_pmk[32] = {{{first.values()}}};\n")
    if len(networks) > 1:
        header += ("#define CEDARMAC_SAVED_NETWORKS 1\n"
                   "static const sta_network_t saved_networks[] = {\n"
                   "    {TEST_SSID, TEST_CHANNEL, TEST_SECURITY, network_pmk},\n")
        for item in networks[1:]:
            header += (f'    {{"{item.escaped()}", {item.channel}, PERSONAL_{item.security}, '
                       f'(const uint8_t[32]){{{item.values()}}}}},\n')
        header += "};\n"
    return header


def read_station(path):
    # Only accept byte-for-byte output from this tool. Never execute,
    # compile or silently drop an unfamiliar part of an existing profile.
    invalid = ValueError("Cannot edit this profile. Keep a private copy and check its format.")
    if path.is_symlink():
        raise invalid
    if not path.exists():
        return []
    if not path.is_file() or path.stat().st_size > 4096:
        raise invalid
    data = path.read_bytes()
    names = re.findall(rb'"((?:\\x[0-9a-f]{2}){1,32})"', data)
    channels = re.findall(rb'(?:TEST_CHANNEL |", )([0-9]{1,2})', data)
    modes = re.findall(rb'PERSONAL_(WPA2?)', data)
    keys = re.findall(rb'\{(0x[0-9a-f]{2}(?:, 0x[0-9a-f]{2}){31})\}', data)
    networks = []
    for name, channel, mode, key in zip(names, channels, modes, keys):
        ssid = bytes.fromhex(name.replace(b"\\x", b"").decode("ascii"))
        pmk = bytes(int(b, 16) for b in key.split(b", "))
        if b"\0" in ssid or int(channel) > 13:
            raise invalid
        networks.append(Network(ssid, int(channel), mode.decode("ascii"), pmk))
    if not 1 <= len(networks) <= MAX_NETWORKS or render(networks).encode("ascii") != data:
        raise invalid
    return networks


def save(profile, content):
    # mkstemp permissions and same-directory replacement also cover
    # temporary files if writing fails midway.
    out = tempfile.NamedTemporaryFile(mode="w", encoding="ascii", prefix=profile.name + ".",
                                      dir=profile.parent, delete=False)
    try:
        with out:
            out.write(content)
            out.flush()
            os.fsync(out.fileno())
        os.replace(out.name, profile)
    except BaseException:
        Path(out.name).unlink(missing_ok=True)
        raise


def derive_key(ssid: bytes, password: str) -> bytes:
    if len(password) == 64:
        try:
            key = bytes.fromhex(password)
            if len(key) == 32:
                return key
        except ValueError:
            pass
    if not 8 <= len(password) <= 63 or not all(32 <= ord(c) <= 126 for c in password):
        raise ValueError("Use 8–63 printable ASCII characters or a 64-digit hexadecimal PSK")
    return hashlib.pbkdf2_hmac("sha1", password.encode("ascii"), ssid, 4096, 32)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ssid", nargs="?", help="Network name (1–32 bytes). Omit to enter privately.")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--softap", action="store_true",
                        help="Configure a separate WPA2 access point profile")
    action.add_argument("--dual-softap", action="store_true",
                        help="Configure two WPA2 networks on one channel for the virtual AP example")
    action.add_argument("--append", action="store_true", help="Add a lower-priority station network")
    action.add_argument("--remove", type=int, choices=range(1, MAX_NETWORKS + 1),
                        help="Remove a saved station network by position, starting at 1")
    parser.add_argument("--security", choices=("wpa2", "wpa"),
                        help="WPA2 by default. Select WPA only for legacy devices.")
    parser.add_argument("--channel", type=int, choices=range(14),
                        help="Station default 0 scans 1–11. SoftAP uses 1–11, default 6.")
    args = parser.parse_args()
    softap = args.softap or args.dual_softap
    if args.remove and any(x is not None for x in (args.ssid, args.channel, args.security)):
        parser.error("--remove takes only a position")
    args.security = args.security or "wpa2"
    if args.channel is None:
        args.channel = 6 if softap else 0
    if softap and (args.security != "wpa2" or not 1 <= args.channel <= 11):
        parser.error("SoftAP requires WPA2 and a channel from 1 to 11")
    profile = DUAL_LOCAL if args.dual_softap else AP_LOCAL if args.softap else LOCAL
    warnings.simplefilter("error", getpass.GetPassWarning)
    try:
        networks = [] if softap else read_station(profile)
        if args.remove:
            if len(networks) <= 1 or args.remove > len(networks):
                parser.error("Choose an existing entry and leave at least one private network")
            del networks[args.remove - 1]
            save(profile, render(networks))
            print(f"Removed station entry. {len(networks)} remaining. Rebuild and flash to apply.")
            return
        if args.append and len(networks) >= MAX_NETWORKS:
            parser.error(f"At most {MAX_NETWORKS} station networks are supported")
        if networks and not args.append:
            del networks[0]
        for i in range(2 if args.dual_softap else 1):
            label = ("Primary", "Second")[i] if args.dual_softap else "Wi-Fi"
            name = args.ssid if not i else None
            if name is None:
                name = getpass.getpass(f"{label} SSID (hidden): ")
            ssid = name.encode("utf-8")
            if not name.isprintable() or not 1 <= len(ssid) <= 32:
                parser.error("Use a printable SSID of 1–32 bytes")
            if any(n.ssid == ssid for n in networks):
                parser.error("This network is already saved")
            pmk = derive_key(ssid, getpass.getpass(f"{label} passphrase or PSK (hidden): "))
            item = Network(ssid, args.channel, args.security.upper(), pmk)
            networks.insert(len(networks) if args.append or i else 0, item)
    except (EOFError, getpass.GetPassWarning):
        parser.error("A terminal with echo disabled is required")
    except ValueError as error:
        parser.error(str(error))

    save(profile, render(networks, softap))
    print(f"Configured {args.security.upper()}-Personal. Keep {profile.name} and build outputs private.")


if __name__ == "__main__":
    main()
