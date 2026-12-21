#!/usr/bin/env python3
"""Compare unmodified ESP-IDF station applications in fresh build directories."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

CEDAR = Path(__file__).resolve().parents[1]
EXAMPLE = "examples/wifi/getting_started/station"
PROFILES = (
    # Label, use CedarMAC, include SoftAP, optional DMA count
    ("stock", False, False, None),
    ("stock-ap", False, True, None),
    ("full", True, True, None),
    ("station", True, False, 10),
    ("station-4", True, False, 4),
)


def profiles(optimization):
    for entry in PROFILES:
        yield (*entry, None)
    if optimization == "size":
        yield ("station-4-rx", True, False, 4, (True, False))
    elif optimization == "perf":
        yield ("station-4-flash", True, False, 4, (False, False))
        yield ("station-4-rx", True, False, 4, (True, False))
        yield ("station-4-tx", True, False, 4, (False, True))


def measure(build, cedar, ap, buffers, optimization, iram=None):
    cfg = json.loads((build / "config/sdkconfig.json").read_text())
    expected = {"IDF_TARGET": "esp32", "ESPTOOLPY_FLASHMODE": "dio",
                "ESPTOOLPY_FLASHSIZE": "4MB", "ESP_WIFI_SOFTAP_SUPPORT": ap,
                "COMPILER_OPTIMIZATION_" + optimization.upper(): True,
                "CEDARMAC_IDF_API": cedar, "CEDARMAC_STA_ONLY": cedar and not ap}
    if buffers:
        expected["CEDARMAC_RX_BUFFERS"] = buffers
    if cedar:
        rx, tx = iram if iram is not None else (optimization == "perf",) * 2
        expected.update(CEDARMAC_RX_IRAM_OPT=rx, CEDARMAC_TX_IRAM_OPT=tx)
    for key, value in expected.items():
        if cfg.get(key, False) != value:
            raise RuntimeError(f"{build.name} requires CONFIG_{key}={value}")
    path = build / "wifi_station.map"
    archives = {Path(line[5:]).name for line in path.read_text().splitlines() if line.startswith("LOAD ")}
    vendor = {"libnet80211.a", "libpp.a"}
    if (("libcedarmac.a" in archives) != cedar or
            (cedar and archives & vendor) or (not cedar and not vendor <= archives)):
        raise RuntimeError(f"Unexpected Wi-Fi archives in {path}")
    raw = subprocess.check_output([sys.executable, "-m", "esp_idf_size", "--format", "json2", path])
    layout = {item["name"]: item["used"] for item in json.loads(raw)["layout"]}
    return path.with_suffix(".bin").stat().st_size, layout["DRAM"], layout["IRAM"]


def compare(sdk, out, optimization):
    out.mkdir(mode=0o700, parents=True, exist_ok=False)
    app = out / "example"
    app.mkdir()
    # Never copy the user's sdkconfig, existing builds or saved profiles.
    archive = subprocess.check_output(["git", "-C", sdk, "archive", "HEAD:" + EXAMPLE])
    subprocess.run(["tar", "-x", "-C", app], input=archive, check=True)
    version = subprocess.check_output(["git", "-C", sdk, "describe", "--tags", "--always"], text=True)
    print(f"ESP-IDF {version.strip()}, {optimization}, bytes")
    print(f"{'Build':<16} {'App image':>10} {'DRAM':>10} {'IRAM':>10}", flush=True)
    for label, cedar, ap, buffers, iram in profiles(optimization):
        build = out / label
        defaults = out / (label + ".defaults")
        settings = ["ESPTOOLPY_FLASHSIZE_4MB=y", "ESPTOOLPY_FLASHMODE_DIO=y",
                    "COMPILER_OPTIMIZATION_" + optimization.upper() + "=y"]
        if buffers:
            settings.extend(["CEDARMAC_STA_ONLY=y", f"CEDARMAC_RX_BUFFERS={buffers}"])
        if iram is not None:
            for path, enabled in zip(("RX", "TX"), iram):
                settings.append(f"CEDARMAC_{path}_IRAM_OPT={'y' if enabled else 'n'}")
        if not cedar and ap:
            settings.append("ESP_WIFI_SOFTAP_SUPPORT=y")
        defaults.write_text("".join("CONFIG_" + s + "\n" for s in settings))
        # The stock example disables SoftAP. CedarMAC derives the same
        # internal setting from its station-only switch.
        files = str(defaults) if cedar else f"{app / 'sdkconfig.defaults'};{defaults}"
        command = ["idf.py", "-B", build, "-D", f"SDKCONFIG={out / (label + '.conf')}",
                   "-D", f"SDKCONFIG_DEFAULTS={files}"]
        if cedar:
            command.extend(["-D", f"EXTRA_COMPONENT_DIRS={CEDAR / 'components'}"])
        with (out / (label + ".log")).open("w") as log:
            run = subprocess.run(command + ["build"], cwd=app, env=dict(os.environ, IDF_TARGET="esp32"),
                                 stdout=log, stderr=subprocess.STDOUT)
            if run.returncode:
                raise RuntimeError(f"Build failed. See {log.name}")
        flash, dram, code = measure(build, cedar, ap, buffers, optimization, iram)
        print(f"{label:<16} {flash:10} {dram:10} {code:10}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new directory for the example, logs and build files")
    parser.add_argument("--optimization", choices=("debug", "size", "perf"), default="debug")
    args = parser.parse_args()
    if "IDF_PATH" not in os.environ:
        parser.error("activate an unpatched ESP-IDF v6.1.1 checkout first")
    sdk = Path(os.environ["IDF_PATH"])
    if not (sdk / "components/esp_wifi/lib/esp32/libnet80211.a").is_file():
        parser.error("use an unpatched ESP-IDF checkout with its Wi-Fi submodule")
    try:
        compare(sdk, args.output.resolve(), args.optimization)
    except FileExistsError:
        parser.error("choose a new directory to avoid reusing previous settings")
    except (OSError, RuntimeError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()
