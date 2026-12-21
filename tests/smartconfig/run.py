#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run software regression tests in ESP Emulator 1.6.0. For over-the-air setup use tools/esptouch_v2.py."""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

APP = Path(__file__).resolve().parent


def firmware(app, build, options=(), stock=False):
    cmd = ["idf.py", "-C", app, "-B", build, "-D", "IDF_TARGET=esp32",
           "-D", f"SDKCONFIG={build / 'sdkconfig'}", *options, "build"]
    subprocess.run(cmd, check=True, env=dict(os.environ, IDF_COMPONENT_MANAGER="0"))
    link_map, = build.glob("*.map")
    inputs = {Path(line[5:]).name for line in link_map.read_text().splitlines() if line.startswith("LOAD ")}
    vendor = {"libnet80211.a", "libpp.a", "libsmartconfig.a"}
    if ("libcedarmac.a" in inputs) == stock or (inputs & vendor) != (vendor if stock else set()):
        raise SystemExit("Unexpected SmartConfig libraries. Use an unmodified ESP-IDF checkout.")
    if not stock:
        subprocess.run([sys.executable, APP.parent / "idf_api_check.py", build], check=True)
    subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", "merge-bin",
                    "--output", "image.bin", "--pad-to-size", "4MB", "@flash_args"],
                   cwd=build, check=True)


def exercise(emu, build, mode, password, marker):
    image = shutil.copyfile(build / "image.bin", build / "flash.bin")
    cmd = [emu, "--chip", "esp32", "--firmware", image, "--net", "user,net=10.0.2.0/24",
           "--wifi-ssid", "fixture", "--wifi-auth", mode, "--wifi-password", password,
           "--wifi-fw-ap-password", "", "--log-color", "never", "--timeout", "100s",
           "--exit-on", marker]
    run = subprocess.run(cmd, cwd=build, stdin=subprocess.DEVNULL, capture_output=True,
                         timeout=120, text=True, errors="replace")
    # esp-emu can exit successfully after a timeout or a guest reset.
    lines = run.stdout.splitlines()
    if run.returncode or run.stdout.count(marker) != 1 or run.stdout.count("Calling app_main()") != 1:
        raise SystemExit("\n".join(run.stderr.splitlines()[-4:] + lines[-16:]))
    for line in lines:
        if line.startswith("TEST ") or marker in line:
            print(line)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emu", default="esp-emu", help="path to esp-emu")
    parser.add_argument("--sdk-example", action="store_true",
                        help="also check stock and CedarMAC startup of ESP-IDF's wifi/smart_config")
    args = parser.parse_args()
    emulator = shutil.which(args.emu)
    if not emulator or not shutil.which("idf.py") or not os.environ.get("IDF_PATH"):
        parser.error("Activate ESP-IDF and supply the path to esp-emu")
    emu = Path(emulator).resolve()
    with tempfile.TemporaryDirectory(prefix="cedar-sc-") as work:
        build = Path(work) / "test"
        firmware(APP, build, ["-D", f"SDKCONFIG_DEFAULTS={APP / 'sdkconfig.defaults'}"])
        exercise(emu, build, "open", "", "SMARTCONFIG OPEN PASS")
        exercise(emu, build, "wpa2-psk", "only-a-test", "SMARTCONFIG WPA2 PASS")
        if args.sdk_example:
            example = Path(os.environ["IDF_PATH"]) / "examples/wifi/smart_config"
            defaults = Path(work) / "cedar.defaults"
            defaults.write_text("CONFIG_CEDARMAC_SMARTCONFIG=y\n")
            for driver in ("stock", "cedar"):
                directory = Path(work) / driver
                options = ["-D", f"EXTRA_COMPONENT_DIRS={APP.parents[1] / 'components'}",
                           "-D", f"SDKCONFIG_DEFAULTS={defaults}"] if driver == "cedar" else []
                firmware(example, directory, options, stock=driver == "stock")
                exercise(emu, directory, "open", "", "smartconfig_example: Scan done")


if __name__ == "__main__":
    main()
