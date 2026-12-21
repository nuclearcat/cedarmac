#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check ESP32 Wi-Fi profile acceptance, readback and stock NVS behavior in ESP Emulator."""
import argparse
import csv
import difflib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

APP = Path(__file__).resolve().parent
VARIANTS = {"stock": ["stock"], "default": [], "options": ["cedar"], "split": ["cedar", "split"]}


def build(directory, variant):
    stock = variant == "stock"
    files = [APP / f"{name}.defaults" for name in ["sdkconfig", *VARIANTS[variant]]]
    cmd = ["idf.py", "-C", APP, "-B", directory, "-D", "IDF_TARGET=esp32",
           "-D", f"SDKCONFIG={directory / 'sdkconfig'}",
           "-D", "SDKCONFIG_DEFAULTS=" + ";".join(map(str, files))]
    if not stock:
        cmd.extend(["-D", f"EXTRA_COMPONENT_DIRS={APP.parents[1] / 'components'}"])
    proc = subprocess.run(cmd + ["build"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if proc.returncode:
        raise RuntimeError(proc.stdout[-3000:])
    config = json.loads((directory / "config/sdkconfig.json").read_text())
    for path in files:
        for name in re.findall(r"^CONFIG_(\w+)=y$", path.read_text(), re.M):
            if not config.get(name):
                raise RuntimeError(f"{variant} did not enable {name}")
    entries = (directory / "wifi_profiles.map").read_text().splitlines()
    inputs = {Path(line[5:]).name for line in entries if line.startswith("LOAD ")}
    vendor = {"libnet80211.a", "libpp.a"}
    if ("libcedarmac.a" in inputs) == stock or (inputs & vendor) != (vendor if stock else set()):
        raise RuntimeError(f"Wrong Wi-Fi libraries for {variant}. Use an unmodified ESP-IDF checkout.")
    # Merge the generated stock test record only into our local emulator image.
    offset = (directory / "nvs_offset").read_text().strip()
    subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", "merge-bin",
                    "--output", "image.bin", "--pad-to-size", "4MB", "@flash_args", offset, "nvs.bin"],
                   cwd=directory, stdout=subprocess.DEVNULL, check=True)
    return directory / "image.bin"


def boot(emu, image):
    flash = shutil.copyfile(image, image.with_name("flash.bin"))
    cmd = [emu, "--chip", "esp32", "--firmware", flash, "--net", "user,net=10.0.2.0/24",
           "--wifi-ssid", "fixture", "--wifi-auth", "open", "--wifi-password", "",
           "--wifi-fw-ap-password", "", "--log-color", "never", "--timeout", "30s",
           "--exit-on", "PROBE DONE"]
    proc = subprocess.run(cmd, cwd=image.parent, stdin=subprocess.DEVNULL, capture_output=True,
                          timeout=60, text=True, errors="replace")
    lines = proc.stdout.splitlines()
    if proc.returncode or lines.count("PROBE DONE") != 1 or proc.stdout.count("Calling app_main()") != 1:
        raise RuntimeError("\n".join(proc.stderr.splitlines()[-3:] + lines[-15:]))
    return [line[6:] for line in lines if line.startswith("PROBE ")]


def expected(rows, variant):
    # The stock fixture is read before the 23 cases. CedarMAC's NVS switch
    # controls its own namespace even when a stock profile exists.
    result = [f"stored nvs={int(variant != 'default')} loaded={int(variant == 'stock')}"]
    for row in rows:
        code = row[variant]
        fields = row["readback"] if code == "ESP_OK" else ""
        result.append(f"{row['case']} {code} {fields}".rstrip())
    return result + ["DONE"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emu", default="esp-emu", help="ESP Emulator executable")
    parser.add_argument("--repeat", type=int, default=3, help="fresh boots per build")
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    emu = shutil.which(args.emu)
    if not emu or not os.environ.get("IDF_PATH") or not shutil.which("idf.py"):
        parser.error("activate ESP-IDF v6.1.1 and install ESP Emulator or supply --emu")
    os.environ["IDF_COMPONENT_MANAGER"] = "0"
    with (APP / "esp32.csv").open() as file:
        rows = list(csv.DictReader(file))
    if len({row["case"] for row in rows}) != len(rows):
        raise ValueError("Duplicate profile case in esp32.csv")
    for variant in VARIANTS:
        print(f"Building {variant}", flush=True)
        reference = expected(rows, variant)
        with tempfile.TemporaryDirectory(prefix="cedar-profiles-") as tmp:
            image = build(Path(tmp), variant)
            for i in range(args.repeat):
                actual = boot(Path(emu).resolve(), image)
                if actual != reference:
                    print("\n".join(difflib.unified_diff(reference, actual, "esp32.csv", variant, lineterm="")))
                    raise SystemExit(f"Profile behavior changed on {variant} boot {i + 1}")
        count = sum(row[variant] == "ESP_OK" for row in rows)
        print(f"PASS  {variant} x{args.repeat}  {count}/{len(rows)} accepted, {reference[0]}", flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        raise SystemExit(str(error)) from error
