#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare requested ESP-IDF Wi-Fi switches with a configured CedarMAC project."""
import argparse
from pathlib import Path
import re


def compare(requests, header):
    # Read boolean settings only. Application options such as ESP_WIFI_SSID
    # and ESP_WIFI_PASSWORD share this prefix and must stay out of reports.
    wanted = {}
    for line in requests.splitlines():
        if m := re.fullmatch(r"(CONFIG_ESP_WIFI_[A-Z0-9_]+)=([yn])", line.strip()):
            wanted[m[1]] = m[2]
        elif m := re.fullmatch(r"# (CONFIG_ESP_WIFI_[A-Z0-9_]+) is not set", line.strip()):
            wanted[m[1]] = "n"
    # sdkconfig.h includes the SDK's compatibility aliases. sdkconfig.json
    # contains only the new names, which would hide successful mappings.
    flags = dict(re.findall(r"^#define (CONFIG_\w+) (1|CONFIG_\w+)$", header, re.M))
    if "CONFIG_CEDARMAC_IDF_API" not in flags:
        raise ValueError("Expected a configured CedarMAC ESP-IDF API build")
    differences = []
    for name, value in sorted(wanted.items()):
        actual = "y" if name in flags else "n"
        if actual != value:
            differences.append(f"{name} requested {value}, effective {actual}")
    return differences


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="CedarMAC build directory after idf.py reconfigure")
    parser.add_argument("settings", type=Path, nargs="+", help="original sdkconfig or defaults in order")
    args = parser.parse_args()
    try:
        requests = "\n".join(path.read_text() for path in args.settings)
        header = (args.build / "config/sdkconfig.h").read_text()
        differences = compare(requests, header)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    if differences:
        print("\n".join(differences))
        raise SystemExit(1)
    print("No differences in requested ESP_WIFI boolean settings.")


if __name__ == "__main__":
    main()
