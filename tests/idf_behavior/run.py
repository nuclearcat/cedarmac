#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare ESP-IDF and CedarMAC API traces in ESP Emulator. For board tests see tests/wifi_pair.py."""
import argparse
import difflib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from typing import NamedTuple

APP = Path(__file__).resolve().parent
ROOT = APP.parents[1]
REFERENCE = APP / "esp32.txt"


class Call(NamedTuple):
    api: str
    code: int | None
    name: str
    fields: str

    def describe(self):
        status = self.name if self.code is None else f"{self.name}({self.code})"
        return status if self.fields == "-" else f"{status} {self.fields}"


def parse(output):
    """Preserve callback order within each stage, independent of API return timing."""
    lines = output.splitlines()
    if lines.count("COMPARE BEGIN") != 1 or lines.count("COMPARE END") != 1:
        raise ValueError("Incomplete or restarted probe")
    stages = {}
    stage = None
    for line in lines[lines.index("COMPARE BEGIN") + 1:lines.index("COMPARE END")]:
        kind, _, rest = line.partition(" ")
        if kind == "STAGE":
            if not rest or rest in stages:
                raise ValueError(f"Empty or duplicate stage {rest}")
            stage = rest
            calls, events = stages[stage] = ({}, [])
        elif stage is None:
            raise ValueError("Record before first stage")
        elif kind == "EVENT":
            events.append(rest)
        elif kind in ("CASE", "VALUE", "SKIP"):
            key, api, *args = rest.split()
            if not key.startswith(stage + ".") or key in calls or not api.startswith("esp_wifi_"):
                raise ValueError(f"Unexpected or duplicate call {key}")
            if kind == "CASE":
                code, name, fields = args
                calls[key] = Call(api, int(code), name, fields)
            elif kind == "VALUE":
                value, = args
                calls[key] = Call(api, None, kind, str(int(value)))
            else:
                calls[key] = Call(api, None, kind, "-")
        elif kind == "ADJUSTED":
            print(f"  Emulator adapter adjusted {int(rest)} receive lengths")
        else:
            raise ValueError(f"Unexpected probe output {line!r}")
    if not stages or next(iter(stages)) != "cold" or next(reversed(stages)) != "done":
        raise ValueError("Incomplete stage list")
    return stages


def event_names(events):
    return [event.partition(" ")[0] for event in events]


def compare(stock, cedar, versions):
    if list(stock) != list(cedar):
        raise ValueError("Different stage lists")
    report = [f"# ESP32, {versions}",
              "# ESP-IDF result | CedarMAC result. Identical results appear once.",
              "# EVENT rows preserve callback order. '-' means no events."]
    apis = set()
    same = codes = values = skipped = 0
    event_stages = sequence_diffs = field_diffs = 0
    for stage, (left, first) in stock.items():
        right, second = cedar[stage]
        if list(left) != list(right):
            raise ValueError(f"Different call lists in {stage}")
        for key, a in left.items():
            b = right[key]
            if a.api != b.api:
                raise ValueError(f"Different functions for {key}")
            apis.add(a.api)
            if "SKIP" in (a.name, b.name):
                skipped += 1
            elif a.code != b.code:
                codes += 1
            elif a.fields != b.fields:
                values += 1
            else:
                same += 1
            row = f"{key} {a.api} {a.describe()}"
            report.append(row if a == b else row + " | " + b.describe())
        if first or second:
            event_stages += 1
            row = f"EVENT {stage} " + (" > ".join(first) or "-")
            if first != second:
                if event_names(first) != event_names(second):
                    sequence_diffs += 1
                else:
                    field_diffs += 1
                row += " | " + (" > ".join(second) or "-")
            report.append(row)
    print(f"{len(apis)} API names, {same + codes + values} paired calls, {same} matched, "
          f"{codes} different codes, {values} different values, {skipped} unpaired")
    print(f"{event_stages} stages with events, {sequence_diffs} with different counts or order, "
          f"{field_diffs} with different fields only")
    return "\n".join(report) + "\n", bool(codes or values or skipped or sequence_diffs or field_diffs)


def expected_report(ap_compat, prefer_ht40=False):
    # For selected rows, require both drivers to reproduce the recorded
    # stock result. All other expectations and the observed traces stay intact.
    matches = set()
    if ap_compat:
        matches.update(("flash.mode", "init.mode", "dual20_stop.mode", "EVENT ap20", "EVENT ap20_restart"))
    if prefer_ht40:
        matches.update(f"{stage}.{key}" for stage in ("sta", "sta_other", "ap", "ap_other", "running")
                       for key in ("bw", "bws"))
        matches.add("EVENT softap")
    lines = REFERENCE.read_text().splitlines()
    for i, row in enumerate(lines):
        key = row.partition(" ")[0] if not row.startswith("EVENT ") else " ".join(row.split()[:2])
        if key in matches:
            lines[i] = row.partition(" | ")[0]
        elif prefer_ht40 and key == "EVENT dual":
            # The previous AP used HT40. APSTA still starts on HT20.
            lines[i] = row.partition(" | ")[0] + " | HOME 6,1,1,0 > STA_START > HOME 1,0,6,0 > AP_START"
    return "\n".join(lines) + "\n"


def build(driver, directory, ap_compat=False, prefer_ht40=False, *, retries=False):
    print(f"Building {driver}", flush=True)
    directory.mkdir(parents=True, exist_ok=True)
    defaults = f"{APP / 'sdkconfig.defaults'};{APP / (driver + '.defaults')}"
    if ap_compat:
        defaults += f";{APP / 'ap-compat.defaults'}"
    if prefer_ht40:
        defaults += f";{APP / 'ht40.defaults'}"
    cmd = ["idf.py", "-C", APP, "-B", directory, "-D", "IDF_TARGET=esp32",
           "-D", f"CEDARMAC_RETRY_TEST={'ON' if retries else 'OFF'}",
           "-D", f"SDKCONFIG={directory / 'sdkconfig'}", "-D", f"SDKCONFIG_DEFAULTS={defaults}"]
    if driver == "cedar":
        cmd.extend(["-D", f"EXTRA_COMPONENT_DIRS={ROOT / 'components'}"])
    log = directory / "behavior.log"
    with log.open("w") as out:
        try:
            subprocess.run(cmd + ["build"], stdout=out, stderr=subprocess.STDOUT, check=True)
            subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", "merge-bin",
                            "--output", "image.bin", "--pad-to-size", "4MB", "@flash_args"],
                           cwd=directory, stdout=out, stderr=subprocess.STDOUT, check=True)
        except subprocess.CalledProcessError as exc:
            raise RuntimeError(f"Build failed. See {log}") from exc
    cfg = json.loads((directory / "config/sdkconfig.json").read_text())
    link = (directory / "compare_wifi.map").read_text().splitlines()
    inputs = {Path(line[5:]).name for line in link if line.startswith("LOAD ")}
    stock = {"libnet80211.a", "libpp.a"}
    is_cedar = driver == "cedar"
    if (cfg["IDF_TARGET"] != "esp32" or bool(cfg.get("CEDARMAC_IDF_API")) != is_cedar or
            ("libcedarmac.a" in inputs) != is_cedar or
            (inputs & stock) != (set() if is_cedar else stock)):
        raise RuntimeError(f"Wrong Wi-Fi libraries for {driver}. Use an unmodified ESP-IDF tree.")
    if not (cfg["ESP_WIFI_NVS_ENABLED"] and cfg["ESP_WIFI_SOFTAP_SUPPORT"] and
            cfg.get("LWIP_ND6_SUPPORT_STATIC_ENTRIES") and
            (cfg["CEDARMAC_NVS"] and cfg["CEDARMAC_CSI"] if is_cedar else cfg["ESP_WIFI_CSI_ENABLED"])):
        raise RuntimeError(f"Unexpected {driver} settings. Use a clean build directory.")
    if is_cedar and any(bool(cfg.get(name)) != ap_compat for name in
                        ("CEDARMAC_IDF_DEFAULT_AP", "CEDARMAC_IDF_AP_START_EVENTS")):
        raise RuntimeError("Unexpected CedarMAC AP options. Use a clean build directory.")
    if is_cedar and any(bool(cfg.get(name)) != prefer_ht40 for name in
                        ("CEDARMAC_HT40", "CEDARMAC_AP_HT40", "CEDARMAC_IDF_PREFER_HT40")):
        raise RuntimeError("Unexpected CedarMAC HT40 options. Use a clean build directory.")
    return directory / "image.bin"


def boot(emu, image):
    # Each emulator gets a fresh copy, including its own empty NVS partition.
    with tempfile.TemporaryDirectory() as work:
        flash = shutil.copyfile(image, Path(work) / "flash.bin")
        cmd = [emu, "--chip", "esp32", "--firmware", flash, "--net", "user,net=10.0.2.0/24",
               "--wifi-ssid", "fixture", "--wifi-auth", "open", "--wifi-password", "",
               "--wifi-fw-ap-password", "", "--log-color", "never", "--timeout", "30s",
               "--exit-on", "COMPARE END"]
        proc = subprocess.run(cmd, cwd=work, stdin=subprocess.DEVNULL, capture_output=True,
                              timeout=60, text=True, errors="replace")
        try:
            proc.check_returncode()
            return parse(proc.stdout)
        except (ValueError, subprocess.CalledProcessError) as exc:
            tail = "\n".join((proc.stderr.splitlines()[-3:] + proc.stdout.splitlines()[-10:]))
            raise RuntimeError(f"{exc}\n{tail}") from exc


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emu", default="esp-emu", help="ESP Emulator executable")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-idf-behavior")
    parser.add_argument("--repeat", type=int, default=3, help="fresh boots per driver")
    parser.add_argument("--report", type=Path, help="also save the comparison to this file")
    parser.add_argument("--ap-compat", action="store_true",
                        help="enable and check the optional AP default and startup events")
    parser.add_argument("--prefer-ht40", action="store_true",
                        help="enable and check HT40 preference in both roles")
    parser.add_argument("--strict", action="store_true", help="fail even on known differences")
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    sdk = os.environ.get("IDF_PATH")
    if not sdk or not shutil.which("idf.py"):
        parser.error("Activate ESP-IDF first")
    if not (Path(sdk) / "components/esp_wifi/lib/esp32/libnet80211.a").is_file():
        parser.error("The reference build needs an unmodified ESP-IDF with its Wi-Fi libraries")
    emu = shutil.which(args.emu)
    if not emu:
        parser.error("Install ESP Emulator or supply --emu")
    idf_version = subprocess.check_output(["idf.py", "--version"], text=True).splitlines()[-1]
    emu_version = subprocess.check_output([emu, "--version"], stderr=subprocess.STDOUT,
                                          text=True).splitlines()[-1]
    versions = f"{idf_version} and {emu_version}"
    if args.ap_compat:
        versions += ", CedarMAC AP compatibility"
    if args.prefer_ht40:
        versions += ", CedarMAC HT40 preference"
    print(versions)
    expected = expected_report(args.ap_compat, args.prefer_ht40)
    results = []
    for driver in ("stock", "cedar"):
        compat = args.ap_compat and driver == "cedar"
        wide = args.prefer_ht40 and driver == "cedar"
        variant = driver + ("-ap-compat" if compat else "") + ("-ht40" if wide else "")
        image = build(driver, args.build_dir.resolve() / variant, compat, wide)
        for i in range(args.repeat):
            print(f"Running {driver} {i + 1}/{args.repeat}", flush=True)
            trace = boot(Path(emu).resolve(), image)
            if i == 0:
                results.append(trace)
            elif trace != results[-1]:
                stages = set(trace) | set(results[-1])
                changed = sorted(k for k in stages if trace.get(k) != results[-1].get(k))
                raise RuntimeError(f"{driver} trace changed between boots in {', '.join(changed)}")
    report, differences = compare(*results, versions)
    if args.report:
        args.report.write_text(report)
    if report.splitlines()[1:] != expected.splitlines()[1:]:
        sys.stdout.writelines(difflib.unified_diff(expected.splitlines(True), report.splitlines(True),
                                                  fromfile=REFERENCE.name, tofile="observed"))
        raise SystemExit("Behavior changed from the recorded comparison")
    print("Recorded comparison reproduced.")
    if args.strict and differences:
        raise SystemExit("Driver differences remain")


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        raise SystemExit(str(error)) from error
