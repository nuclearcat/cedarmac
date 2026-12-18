#!/usr/bin/env python3
"""Configure a Personal network locally. Never put a password on the command line."""
import argparse
import getpass
import hashlib
import os
from pathlib import Path
import tempfile
import warnings

LOCAL = Path(__file__).resolve().parents[1] / "wifi.local.h"
AP_LOCAL = LOCAL.with_name("softap.local.h")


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
    parser.add_argument("--softap", action="store_true",
                        help="Configure a separate WPA2 access point profile")
    parser.add_argument("--security", choices=("wpa2", "wpa"), default="wpa2",
                        help="WPA2 by default. Select WPA only for legacy devices.")
    parser.add_argument("--channel", type=int, choices=range(14),
                        help="Station default 0 scans 1–11. SoftAP uses 1–11, default 6.")
    args = parser.parse_args()
    if args.channel is None:
        args.channel = 6 if args.softap else 0
    if args.softap and (args.security != "wpa2" or not 1 <= args.channel <= 11):
        parser.error("SoftAP requires WPA2 and a channel from 1 to 11")
    profile = AP_LOCAL if args.softap else LOCAL
    warnings.simplefilter("error", getpass.GetPassWarning)
    try:
        name = args.ssid if args.ssid is not None else getpass.getpass("Wi-Fi SSID (hidden): ")
        if not name.isprintable() or not 1 <= len(name.encode("utf-8")) <= 32:
            parser.error("Use a printable SSID of 1–32 bytes")
        ssid = name.encode("utf-8")
        pmk = derive_key(ssid, getpass.getpass("Wi-Fi passphrase or PSK (hidden): "))
    except (EOFError, getpass.GetPassWarning):
        parser.error("A terminal with echo disabled is required")
    except ValueError as error:
        parser.error(str(error))

    escaped = "".join(f"\\x{b:02x}" for b in ssid)
    values = ", ".join(f"0x{b:02x}" for b in pmk)
    # Only a fully written, owner-readable file may replace a working profile.
    with tempfile.NamedTemporaryFile(mode="w", prefix=profile.name + ".", dir=profile.parent,
                                     delete=False) as out:
        out.write("// Private network key. Do not commit or distribute.\n")
        if args.softap:
            out.write(f'#define SOFTAP_SSID "{escaped}"\n')
            out.write(f"#define SOFTAP_CHANNEL {args.channel}\n")
            out.write(f"static const uint8_t softap_pmk[32] = {{{values}}};\n")
        else:
            out.write(f'#define TEST_SSID "{escaped}"\n')
            out.write(f"#define TEST_CHANNEL {args.channel}\n")
            out.write(f"#define TEST_SECURITY PERSONAL_{args.security.upper()}\n")
            out.write(f"static const uint8_t network_pmk[32] = {{{values}}};\n")
    os.replace(out.name, profile)
    print(f"Configured {args.security.upper()}-Personal. Keep {profile.name} and build outputs private.")


if __name__ == "__main__":
    main()
