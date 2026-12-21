#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare retries in ESP Emulator with a virtual AP and 0, 1 or 2 extra attempts per scan mode."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from run import build


def check(emu, image, driver, scan, limit, scenario="failure"):
    ssid = "absent" if scenario == "missing" else "fixture"
    password = "fixture-ap" if scenario == "failure" else "fixture-station"
    # Use a separate flash copy and virtual AP for each connection. Keeping
    # either alive between tests can change the very first auth exchange.
    with tempfile.TemporaryDirectory() as work:
        flash = shutil.copyfile(image, Path(work) / "flash.bin")
        cmd = [emu, "--chip", "esp32", "--firmware", flash, "--net", "user,net=10.0.2.0/24",
               "--wifi-ssid", ssid, "--wifi-auth", "wpa2-psk", "--wifi-password", password,
               "--wifi-fw-ap-password", "", "--log-color", "never", "--timeout", "75s",
               "--inject-on", "RETRY READY", "--inject", str(3 * scan + limit), "--exit-on", "RETRY DONE"]
        proc = subprocess.run(cmd, cwd=work, stdin=subprocess.DEVNULL, capture_output=True,
                              timeout=100, text=True, errors="replace")
    # Count entries into authentication, including attempts which never
    # reach association. A retransmission within one attempt doesn't count.
    marker = "wifi:state: init -> auth " if driver == "stock" else "cedarmac: Authentication attempt 1"
    attempts = proc.stdout.count(marker)
    if scenario == "missing":
        count, event = 0, "disconnected 201"
    elif scenario == "success":
        count, event = 1, "connected"
    else:
        # Stock's first immediate retry fails authentication on this virtual AP.
        reason = 202 if driver == "stock" and limit == 1 else 204
        count, event = limit + 1, f"disconnected {reason}"
    expected = ["RETRY READY", f"RETRY config {scan} {limit}", f"RETRY {event}", "RETRY DONE"]
    records = [line for line in proc.stdout.splitlines() if line.startswith("RETRY ")]
    label = f"{driver} {'all' if scan else 'fast'} retry={limit} {scenario}"
    if proc.returncode or records != expected or attempts != count:
        raise RuntimeError(f"{label} got {attempts} attempts, {records}\n{proc.stderr[-300:]}\n{proc.stdout[-1200:]}")
    return f"PASS  {label} attempts={attempts} {event}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emu", default="esp-emu", help="ESP Emulator executable")
    parser.add_argument("--repeat", type=int, default=1, help="fresh boots per case")
    args = parser.parse_args()
    emu = shutil.which(args.emu)
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    if not emu or not os.environ.get("IDF_PATH") or not shutil.which("idf.py"):
        parser.error("activate ESP-IDF v6.1.1 and install ESP Emulator or supply --emu")
    os.environ["IDF_COMPONENT_MANAGER"] = "0"
    emu = Path(emu).resolve()
    for driver in ("stock", "cedar"):
        with tempfile.TemporaryDirectory(prefix="cedar-retries-") as work:
            image = build(driver, Path(work), retries=True)
            with ThreadPoolExecutor(max_workers=6) as pool:
                for _ in range(args.repeat):
                    cases = [pool.submit(check, emu, image, driver, scan, limit)
                             for scan in (0, 1) for limit in range(3)]
                    cases.extend(pool.submit(check, emu, image, driver, 0, 2, scenario)
                                 for scenario in ("missing", "success"))
                    for case in cases:
                        print(case.result(), flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        raise SystemExit(str(error)) from error
