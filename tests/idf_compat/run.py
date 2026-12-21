#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare the configured ESP32 Wi-Fi APIs using real stock and CedarMAC links."""
import argparse
import csv
import difflib
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

APP = Path(__file__).resolve().parent
ROOT = APP.parents[1]
REFERENCE = APP / "esp32.csv"
PROBE = APP / "main/probe.c"
# esp_netif.h supplies prerequisites for the Wi-Fi headers.
HEADERS = re.findall(r'^#include "(.+\.h)"$', PROBE.read_text(), re.M)
HEADERS.remove("esp_netif.h")


def declarations(build, sdk):
    # -aux-info distinguishes extern functions from macros, inline helpers
    # and function pointer fields. Only count the installed SDK's headers.
    functions = {}
    for line in (build / "wifi.aux").read_text().splitlines():
        match = re.match(r"/\* (.+?):\d+:[^*]+\*/ extern (.+);$", line)
        if not match:
            continue
        path = Path(match[1])
        if not path.is_absolute():
            path = build / path
        if path.name not in HEADERS or sdk not in path.resolve().parents:
            continue
        name = re.search(r"\b(\w+)\s*\(", match[2])
        if not name:
            raise ValueError(f"Unrecognized declaration in {path.name}: {match[2]}")
        previous = functions.setdefault(name[1], path.name)
        if previous != path.name:
            raise ValueError(f"{name[1]} declared in both {previous} and {path.name}")
    if functions.get("esp_wifi_init") != "esp_wifi.h":
        raise ValueError("No Wi-Fi declarations. Check IDF_PATH and the Xtensa compiler.")
    return functions


def link(build, names):
    # A retained pointer to every function makes a missing definition a
    # linker error even when the application never calls that function.
    (build / "wifi_refs.inc").write_text("".join(f"    &{n},\n" for n in sorted(names)))
    result = subprocess.run(["cmake", "--build", build, "--target", "wifi_compat.elf"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                            env=dict(os.environ, LC_ALL="C"))
    missing = set(re.findall(r"undefined reference to .(\w+)", result.stdout))
    if bool(result.returncode) != bool(missing) or missing - names:
        raise RuntimeError(result.stdout[-4000:])
    return missing


def check_driver(driver, build, sdk):
    print(f"Building {driver}", flush=True)
    defaults = [ROOT / "tests/sdkconfig.classic.defaults", APP / "sdkconfig.defaults",
                APP / f"{driver}.defaults"]
    cmd = ["idf.py", "-C", APP, "-B", build, "-D", "IDF_TARGET=esp32",
           "-D", f"SDKCONFIG={build / 'sdkconfig'}",
           "-D", "SDKCONFIG_DEFAULTS=" + ";".join(map(str, defaults))]
    if driver == "cedar":
        cmd.extend(["-D", f"EXTRA_COMPONENT_DIRS={ROOT / 'components'}"])
    # The first build compiles the headers using exactly the project's flags.
    result = subprocess.run(cmd + ["build"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        raise RuntimeError(result.stdout[-4000:])
    config = json.loads((build / "config/sdkconfig.json").read_text())
    required = {key for path in defaults
                for key in re.findall(r"^CONFIG_(\w+)=y$", path.read_text(), re.M)}
    disabled = sorted(key for key in required if not config.get(key))
    if disabled:
        raise RuntimeError(f"{driver} build did not enable {', '.join(disabled)}")
    functions = declarations(build, sdk)
    names = set(functions)
    missing = link(build, names)
    available = names - missing
    if missing:
        # A failed diagnostic link alone cannot establish that the rest link together.
        unresolved = link(build, available)
        if unresolved:
            raise RuntimeError(f"Second link still missing {sorted(unresolved)}")
    symbols = subprocess.check_output(["xtensa-esp32-elf-nm", "-g", "--defined-only",
                                       build / "wifi_compat.elf"], text=True)
    retained = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
    lost = (available | {"wifi_api_references"}) - retained
    if lost:
        raise RuntimeError(f"Functions dropped from {driver} ELF: {sorted(lost)}")
    link_map = (build / "wifi_compat.map").read_text().splitlines()
    archives = {Path(line[5:]).name for line in link_map if line.startswith("LOAD ")}
    stock = {"libnet80211.a", "libpp.a"}
    if driver == "cedar":
        if "libcedarmac.a" not in archives or archives & stock:
            raise RuntimeError("Wrong CedarMAC link inputs")
    elif not stock <= archives or "libcedarmac.a" in archives:
        raise RuntimeError("The comparison requires an unmodified ESP-IDF checkout")
    print(f"{driver}: {len(names)} declared, {len(available)} linked, {len(missing)} declared only")
    return functions, available


def report(stock, cedar, show_missing):
    headers = stock[0] | cedar[0]
    linked = stock[1] & cedar[1]
    gaps = stock[1] - cedar[1]
    print(f"{len(headers)} functions across {len(HEADERS)} headers, {len(linked)} shared, "
          f"{len(gaps)} stock only, {len(cedar[1] - stock[1])} CedarMAC only, "
          f"{len(headers.keys() - stock[1] - cedar[1])} on neither driver")
    output = io.StringIO()
    rows = csv.writer(output, lineterminator="\n")
    rows.writerow(["header", "function", "stock", "cedarmac"])
    for header in HEADERS:
        for name in sorted(n for n in headers if headers[n] == header):
            states = []
            for functions, available in (stock, cedar):
                if name in functions and functions[name] != header:
                    raise ValueError(f"Different headers for {name}")
                states.append("linked" if name in available else
                              "declared only" if name in functions else "absent")
            if show_missing and name in gaps:
                print(f"{header} {name} ({states[1]})")
            rows.writerow([header, name, *states])
    return output.getvalue()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--missing", action="store_true", help="list stock functions missing on CedarMAC")
    parser.add_argument("--report", type=Path, help="write a CSV for review")
    args = parser.parse_args()
    if not os.environ.get("IDF_PATH") or not shutil.which("idf.py"):
        parser.error("activate ESP-IDF v6.1.1 first")
    if args.report and args.report.resolve() == REFERENCE:
        parser.error("write the report outside the saved reference")
    sdk = Path(os.environ["IDF_PATH"]).resolve()
    if not (sdk / "components/esp_wifi/lib/esp32/libnet80211.a").is_file():
        parser.error("use an unmodified ESP-IDF checkout with ESP32 Wi-Fi libraries")
    os.environ["IDF_COMPONENT_MANAGER"] = "0"
    # A cached object alone would omit the compiler's auxiliary output.
    os.environ["IDF_CCACHE_ENABLE"] = "0"
    with tempfile.TemporaryDirectory(prefix="cedar-api-") as tmp:
        stock, cedar = (check_driver(d, Path(tmp) / d, sdk) for d in ("stock", "cedar"))
    current = report(stock, cedar, args.missing)
    if args.report:
        args.report.write_text(current)
    expected = REFERENCE.read_text()
    if current != expected:
        print("".join(difflib.unified_diff(expected.splitlines(True), current.splitlines(True),
                                           fromfile=REFERENCE.name, tofile="observed")))
        raise SystemExit("Wi-Fi API inventory changed")
    print("Recorded ESP32 link coverage reproduced.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error)) from error
