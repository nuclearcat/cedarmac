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
    parser.add_argument("ssid", help="Exact network name (1–32 bytes)")
    parser.add_argument("--security", choices=("wpa2", "wpa"), default="wpa2",
                        help="WPA2 by default. Select WPA only for legacy devices.")
    parser.add_argument("--channel", type=int, choices=range(14), default=0,
                        help="0 scans channels 1–11. Select 12 or 13 explicitly where permitted.")
    args = parser.parse_args()
    ssid = args.ssid.encode("utf-8")
    if not 1 <= len(ssid) <= 32 or not args.ssid.isprintable():
        parser.error("Use a printable SSID of 1–32 bytes")
    warnings.simplefilter("error", getpass.GetPassWarning)
    try:
        pmk = derive_key(ssid, getpass.getpass("Wi-Fi passphrase or PSK (hidden): "))
    except (EOFError, getpass.GetPassWarning):
        parser.error("A terminal with echo disabled is required")
    except ValueError as error:
        parser.error(str(error))

    escaped = "".join(f"\\x{b:02x}" for b in ssid)
    values = ", ".join(f"0x{b:02x}" for b in pmk)
    # Only a fully written, owner-readable file may replace a working profile.
    with tempfile.NamedTemporaryFile(mode="w", prefix=LOCAL.name + ".", dir=LOCAL.parent,
                                     delete=False) as out:
        out.write("// Private network key. Do not commit or distribute.\n")
        out.write(f'#define TEST_SSID "{escaped}"\n')
        out.write(f"#define TEST_CHANNEL {args.channel}\n")
        out.write(f"#define TEST_SECURITY PERSONAL_{args.security.upper()}\n")
        out.write(f"static const uint8_t network_pmk[32] = {{{values}}};\n")
    os.replace(out.name, LOCAL)
    print(f"Configured {args.security.upper()}-Personal. Keep wifi.local.h and build outputs private.")


if __name__ == "__main__":
    main()
