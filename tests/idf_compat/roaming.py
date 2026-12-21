#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Boot both ESP-IDF roaming examples with stock defaults and an MBO-off control."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from check_wifi_config import compare

EXAMPLES = {"roaming_11kvr": "Returned from app_main()", "roaming_app": "wifi_init_sta finished."}
ABORT = "abort() was called"


def configure(app, directory, variant, action):
    cmd = ["idf.py", "-C", app, "-B", directory, "-D", "IDF_TARGET=esp32",
           "-D", f"SDKCONFIG={directory / 'sdkconfig'}"]
    if variant != "stock":
        cmd.extend(["-D", f"EXTRA_COMPONENT_DIRS={ROOT / 'components'}"])
    if variant == "cedar-no-mbo":
        override = app / "disable.defaults"
        override.write_text("CONFIG_CEDARMAC_MBO=n\n")
        cmd.extend(["-D", f"SDKCONFIG_DEFAULTS={app / 'sdkconfig.defaults'};{override}"])
    result = subprocess.run(cmd + [action], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        raise RuntimeError(result.stdout[-3000:])


def check_copy(app, stock):
    # The usual porting path also brings in stock's default NVS opt-in.
    source = json.loads((stock / "config/sdkconfig.json").read_text())
    if not source.get("ESP_WIFI_NVS_ENABLED") or not source.get("ESP_WIFI_MBO_SUPPORT"):
        raise RuntimeError("Stock control lacks NVS or MBO")
    copied = stock.parent / "copied"
    copied.mkdir()
    shutil.copyfile(stock / "sdkconfig", copied / "sdkconfig")
    configure(app, copied, "cedar", "reconfigure")
    config = json.loads((copied / "config/sdkconfig.json").read_text())
    if not config.get("CEDARMAC_MBO") or not config.get("CEDARMAC_RRM_MEASUREMENTS"):
        raise RuntimeError("Copied configuration lost MBO or radio measurements")
    if config.get("CEDARMAC_NVS") or config.get("ESP_WIFI_NVS_ENABLED"):
        raise RuntimeError("Copied configuration enabled profile storage")
    print("PASS  Copied stock configuration enables MBO and measurements with RAM profiles")


def build(app, directory, variant):
    stock = variant == "stock"
    disabled = variant == "cedar-no-mbo"
    configure(app, directory, variant, "build")
    link_map, = directory.glob("*.map")
    inputs = {Path(line[5:]).name for line in link_map.read_text().splitlines() if line.startswith("LOAD ")}
    vendor = {"libnet80211.a", "libpp.a"}
    if ("libcedarmac.a" in inputs) == stock or (inputs & vendor) != (vendor if stock else set()):
        raise RuntimeError(f"Wrong Wi-Fi libraries for {variant}")
    if stock:
        check_copy(app, directory)
    else:
        header = (directory / "config/sdkconfig.h").read_text()
        differences = compare((app / "sdkconfig.defaults").read_text(), header)
        expected = ["CONFIG_ESP_WIFI_SCAN_CACHE requested y, effective n"]
        if app.name == "roaming_app":
            expected.extend(["CONFIG_ESP_WIFI_ENABLE_ROAMING_APP requested y, effective n",
                             "CONFIG_ESP_WIFI_SOFTAP_SUPPORT requested n, effective y"])
        if disabled:
            expected.append("CONFIG_ESP_WIFI_MBO_SUPPORT requested y, effective n")
        if differences != sorted(expected):
            raise RuntimeError(f"Changed settings for {app.name} {variant}: {differences}")
        if "#define CONFIG_CEDARMAC_NVS " in header or "#define CONFIG_ESP_WIFI_NVS_ENABLED " in header:
            raise RuntimeError("Unexpected Wi-Fi profile storage")
        print("\n".join(differences), flush=True)
    subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", "merge-bin",
                    "--output", "image.bin", "--pad-to-size", "4MB", "@flash_args"],
                   cwd=directory, stdout=subprocess.DEVNULL, check=True)
    return directory / "image.bin"


def boot(emu, image, success, disabled):
    flash = shutil.copyfile(image, image.with_name("flash.bin"))
    marker = ABORT if disabled else success
    cmd = [emu, "--chip", "esp32", "--firmware", flash, "--net", "user,net=10.0.2.0/24",
           "--wifi-ssid", "fixture", "--wifi-auth", "open", "--wifi-password", "",
           "--wifi-fw-ap-password", "", "--log-color", "never", "--timeout", "30s",
           "--exit-on", marker]
    result = subprocess.run(cmd, cwd=image.parent, stdin=subprocess.DEVNULL, capture_output=True,
                            timeout=60, text=True, errors="replace", check=True)
    output = result.stdout
    if marker not in output or (ABORT in output) != disabled or (success in output) == disabled:
        raise RuntimeError(f"Unexpected startup result, expected {marker}")
    if disabled and ("ESP_ERR_NOT_SUPPORTED" not in output or
                     "expression: esp_wifi_set_config(WIFI_IF_STA" not in output):
        raise RuntimeError("MBO-off control failed outside the station profile check")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emu", default="esp-emu", help="ESP Emulator executable")
    parser.add_argument("--repeat", type=int, default=3, help="fresh boots per configuration")
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    if not os.environ.get("IDF_PATH") or not shutil.which("idf.py"):
        parser.error("activate ESP-IDF v6.1.1 first")
    emu = shutil.which(args.emu)
    if not emu:
        parser.error("install ESP Emulator or supply --emu")
    sdk = Path(os.environ["IDF_PATH"]).resolve()
    os.environ["IDF_COMPONENT_MANAGER"] = "0"
    for name, marker in EXAMPLES.items():
        for variant in ("stock", "cedar", "cedar-no-mbo"):
            print(f"Building {name} with {variant}", flush=True)
            with tempfile.TemporaryDirectory(prefix="cedar-roam-") as tmp:
                app = Path(tmp) / name
                source = sdk / "examples/wifi/roaming" / name
                # Use the SDK example sources without a local sdkconfig or build products.
                (app / "main").mkdir(parents=True)
                for path in (source / "CMakeLists.txt", source / "sdkconfig.defaults",
                             *(source / "main").glob("*")):
                    if path.is_file() and path.suffix in (".c", ".txt", ".projbuild", ".defaults"):
                        shutil.copyfile(path, app / path.relative_to(source))
                image = build(app, Path(tmp) / "build", variant)
                for _ in range(args.repeat):
                    boot(Path(emu).resolve(), image, marker, variant == "cedar-no-mbo")
            result = "expected MBO rejection" if variant == "cedar-no-mbo" else marker
            print(f"PASS  {name} {variant} x{args.repeat}  {result}", flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        raise SystemExit(str(error)) from error
