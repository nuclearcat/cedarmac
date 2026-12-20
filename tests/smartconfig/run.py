#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build and run the SmartConfig tests on ESP Emulator 1.6.0, without USB."""
import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

APP = Path(__file__).resolve().parent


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
    if run.returncode or lines.count(marker) != 1 or run.stdout.count("Calling app_main()") != 1:
        raise SystemExit("\n".join(run.stderr.splitlines()[-4:] + lines[-16:]))
    for line in lines:
        if line.startswith("TEST ") or line == marker:
            print(line)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emu", default="esp-emu", help="path to esp-emu")
    args = parser.parse_args()
    emulator = shutil.which(args.emu)
    if not emulator or not shutil.which("idf.py"):
        parser.error("Activate ESP-IDF and supply the path to esp-emu")
    with tempfile.TemporaryDirectory(prefix="cedar-sc-") as work:
        build = Path(work)
        subprocess.run(["idf.py", "-C", APP, "-B", build, "-D", "IDF_TARGET=esp32",
                        "-D", f"SDKCONFIG={build / 'sdkconfig'}",
                        "-D", f"SDKCONFIG_DEFAULTS={APP / 'sdkconfig.defaults'}", "build"], check=True)
        subprocess.run([sys.executable, APP.parent / "idf_api_check.py", build], check=True)
        subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", "merge-bin",
                        "--output", "image.bin", "--pad-to-size", "4MB", "@flash_args"],
                       cwd=build, check=True)
        exercise(Path(emulator).resolve(), build, "open", "", "SMARTCONFIG OPEN PASS")
        exercise(Path(emulator).resolve(), build, "wpa2-psk", "only-a-test", "SMARTCONFIG WPA2 PASS")


if __name__ == "__main__":
    main()
