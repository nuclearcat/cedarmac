#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check whether the ESP-IDF power_save example retains optional beacon resampling."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from sdk_examples import ROOT, boot_fixture, configure, copy_example, merge_image

sys.path.insert(0, str(ROOT / "tools"))
from check_wifi_config import compare

WIFI = ("ESP_WIFI_SLP_BEACON_LOST_OPT", "ESP_WIFI_SLP_SAMPLE_BEACON_FEATURE")
OPTIONS = (*WIFI, "EXAMPLE_POWER_SAVE_RESAMPLE")
BEACON = "".join(f"CONFIG_{name}=y\n" for name in WIFI)
OVERLAY = BEACON + "CONFIG_EXAMPLE_POWER_SAVE_RESAMPLE=y\n"
SAMPLER = "esp_wifi_beacon_offset_sample_beacon"


def check(source, directory, stock):
    app = copy_example(source, directory)
    build = directory / "build"
    configure(app, build, stock=stock, overlay=OVERLAY)
    settings = json.loads((build / "config/sdkconfig.json").read_text())
    if any(bool(settings.get(name)) != stock for name in OPTIONS):
        raise RuntimeError("Beacon sampling or example resampling settings changed")
    symbols = subprocess.check_output(["xtensa-esp32-elf-nm", "-g", "--defined-only",
                                       build / "power_save.elf"], text=True)
    names = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
    if "app_main" not in names or (SAMPLER in names) != stock:
        raise RuntimeError("Unexpected power_save ELF or beacon sampling call")
    if stock:
        print("PASS  Stock ESP-IDF retained the beacon sampler")
        return
    header = (build / "config/sdkconfig.h").read_text()
    differences = compare((app / "sdkconfig.defaults").read_text() + "\n" + OVERLAY, header)
    expected = [f"CONFIG_{name} requested y, effective n" for name in (*WIFI, "ESP_WIFI_SLP_IRAM_OPT")]
    if differences != sorted(expected):
        raise RuntimeError(f"Changed power_save settings: {differences}")
    print("\n".join(differences))
    print("PASS  CedarMAC built power_save with resampling disabled")


def reference(directory, emu):
    app = copy_example(Path(__file__).resolve().parent, directory)
    build = directory / "build"
    classic = (ROOT / "tests/sdkconfig.classic.defaults").read_text()
    overlay = classic + "\n" + BEACON + "CONFIG_ESP_PHY_CALIBRATION_AND_DATA_STORAGE=n\n"
    configure(app, build, stock=True, overlay=overlay, definitions=("CEDARMAC_POWER_REFERENCE=ON",))
    image = merge_image(build)
    for _ in range(3):
        output = boot_fixture(emu, image, "POWER PASS")
        if (output.splitlines().count("POWER PASS") != 1 or output.count("POWER sample ") != 4 or
                "abort() was called" in output):
            raise RuntimeError("Stock power reference failed\n" + output[-1200:])
    print("PASS  Stock beacon sampling and coexistence power return codes on three fresh boots")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emu", help="also check the stock calls with this ESP Emulator executable")
    args = parser.parse_args()
    if not os.environ.get("IDF_PATH") or not shutil.which("idf.py"):
        parser.error("activate ESP-IDF v6.1.1 first")
    emu = shutil.which(args.emu) if args.emu else None
    if args.emu and not emu:
        parser.error("ESP Emulator executable not found")
    source = Path(os.environ["IDF_PATH"]).resolve() / "examples/wifi/power_save"
    os.environ["IDF_COMPONENT_MANAGER"] = "0"
    for stock in (True, False):
        with tempfile.TemporaryDirectory(prefix="cedar-power-") as tmp:
            check(source, Path(tmp), stock)
    if emu:
        with tempfile.TemporaryDirectory(prefix="cedar-power-") as tmp:
            reference(Path(tmp), Path(emu).resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        raise SystemExit(str(error)) from error
