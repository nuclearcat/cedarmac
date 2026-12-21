#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the baseline archive. Use idf_compat/run.py for both drivers and all 18 headers."""
import argparse
import json
import os
from pathlib import Path
import re
import shlex
import subprocess


def declared(build, sdk, wifi):
    db = json.loads((build / "compile_commands.json").read_text())
    # In a prebuilt project only consumers of the public API are compiled.
    includes = "-I" + str(wifi / "include")
    entry = next((e for e in db if includes in (e.get("arguments") or shlex.split(e["command"]))), None)
    if not entry:
        raise SystemExit("Build with CONFIG_CEDARMAC_IDF_API=y first.")
    args = entry.get("arguments") or shlex.split(entry["command"])
    flags = [a for a in args if a.startswith(("-D", "-I"))]
    # Retain line markers to count each SDK header independently.
    headers = {h: sdk / "components/esp_wifi/include" / h
               for h in ("esp_wifi.h", "esp_wifi_default.h", "esp_wifi_ap_get_sta_list.h", "esp_wifi_netif.h",
                         "esp_now.h", "esp_smartconfig.h", "smartconfig_ack.h")}
    for name in ("esp_rrm.h", "esp_wnm.h"):
        headers[name] = sdk / "components/wpa_supplicant/esp_supplicant/include" / name
    source = subprocess.check_output(
        ["xtensa-esp32-elf-gcc", *flags, "-E", "-x", "c", "-"],
        input="".join(f'#include "{h}"\n' for h in headers), cwd=entry["directory"], text=True)
    active = None
    lines = {name: [] for name in headers}
    for line in source.splitlines():
        if m := re.match(r'^# \d+ "([^"]+)"', line):
            f = Path(m[1])
            active = f.name if f.name in headers and f.resolve() == headers[f.name].resolve() else None
        elif active:
            lines[active].append(line)
    names = {h: set(re.findall(r"\b((?:esp_|sc_send_ack_)\w+)\s*\(", "\n".join(body)))
             for h, body in lines.items()}
    if "esp_wifi_init" not in names["esp_wifi.h"] or not all(names.values()):
        raise SystemExit("Check that IDF_PATH matches the SDK used for this build.")
    return names


def provided(build, driver):
    # A final ELF retains only the functions the application calls.
    archive = driver / "libcedarmac.a"
    if not archive.is_file():
        archive = build / "esp-idf/cedarmac/libcedarmac.a"
    symbols = subprocess.check_output(["xtensa-esp32-elf-nm", "--defined-only", str(archive)], text=True)
    return set(re.findall(r"\bT ((?:esp_(?:wifi|netif|now|rrm|wnm|smartconfig|esptouch)|sc_send_ack)_\w+)$",
                          symbols, re.M))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, nargs="?", default=Path("build-api"))
    parser.add_argument("--missing", action="store_true", help="list uncovered SDK declarations")
    args = parser.parse_args()
    if "IDF_PATH" not in os.environ:
        parser.error("activate ESP-IDF first")
    info = json.loads((args.build / "project_description.json").read_text())["build_component_info"]
    if "cedarmac" not in info:
        parser.error("the build does not use CedarMAC")
    headers = declared(args.build, Path(os.environ["IDF_PATH"]), Path(info["esp_wifi"]["dir"]))
    actual = provided(args.build, Path(info["cedarmac"]["dir"]))
    sdk = headers.pop("esp_wifi.h")
    config = json.loads((args.build / "config/sdkconfig.json").read_text())
    if not config.get("CEDARMAC_SMARTCONFIG"):
        if (headers.pop("esp_smartconfig.h") | headers.pop("smartconfig_ack.h")) & actual:
            raise SystemExit("SmartConfig was linked despite being disabled")
    if config.get("CEDARMAC_STA_ONLY"):
        if headers.pop("esp_now.h") & actual:
            raise SystemExit("ESP-NOW was linked into the station-only archive")
        print("Station-only build omits all ESP-NOW entry points.")
    # The default interface header also declares NAN and mesh helpers,
    # independently of whether those features are built.
    headers["esp_wifi_default.h"] -= {
        "esp_netif_create_default_wifi_nan", "esp_wifi_set_default_wifi_nan_handlers",
        "esp_netif_create_default_wifi_mesh_netifs",
    }
    for h, names in headers.items():
        if names - actual:
            raise SystemExit(f"Missing {h} functions " + ", ".join(sorted(names - actual)))
        scope = " station and AP" if h == "esp_wifi_default.h" else ""
        count = "the only function" if len(names) == 1 else f"all {len(names)}{scope} functions"
        print(f"CedarMAC defines {count} in {h}.")
        actual -= names
    if actual - sdk:
        raise SystemExit("Unexpected API symbols " + ", ".join(sorted(actual - sdk)))
    print(f"CedarMAC defines {len(actual)} of {len(sdk)} esp_wifi.h functions for this configuration.")
    if args.missing:
        for name in sorted(sdk - actual):
            print(name)
    # The documented inventory covers the baseline configuration. Report
    # conditional declarations above, then check them in the expanded link test.
    optional = sdk & {"esp_wifi_coex_pwr_configure", "esp_wifi_beacon_offset_sample_beacon"}
    if optional:
        print("Checking baseline documentation separately. See tests/idf_compat/run.py "
              "for conditional calls.")
        sdk -= optional
        actual -= optional
    # Keep the inventory usable when adding functions or updating ESP-IDF.
    root = Path(__file__).resolve().parents[1]
    doc = root / "docs/api.md"
    text = doc.read_text()
    coverage = f"{len(actual)} of {len(sdk)}"
    for path in (doc, root / "FEATURES.md", root / "TODO.md"):
        if coverage not in path.read_text():
            raise SystemExit(f"Update {path.name} to report {coverage} Wi-Fi functions")
    missing = len(sdk - actual)
    description = ("No declarations are missing" if not missing else
                   "One declaration is missing" if missing == 1 else f"These {missing} declarations")
    if description not in text:
        raise SystemExit("Update the remaining esp_wifi.h count in docs/api.md")
    for heading, expected in (("API inventory", actual), ("Remaining gaps", sdk - actual)):
        section = text.partition(f"\n## {heading}\n")[2].partition("\n## ")[0]
        if not section:
            raise SystemExit(f"Missing {heading} in docs/api.md")
        documented = re.findall(r"`(esp_wifi_\w+)`", section)
        if len(documented) != len(set(documented)):
            raise SystemExit(f"Duplicate API name in {heading}")
        diff = expected ^ set(documented)
        if diff:
            raise SystemExit(f"Review {heading} for " + ", ".join(sorted(diff)))


if __name__ == "__main__":
    main()
