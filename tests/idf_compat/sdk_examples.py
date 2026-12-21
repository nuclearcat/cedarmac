# SPDX-License-Identifier: MIT
"""Copy and build the pinned ESP-IDF Wi-Fi examples in isolated directories."""
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]


def copy_example(source, directory):
    # Exclude generated files, local sdkconfig settings and build products.
    app = directory / source.name
    (app / "main").mkdir(parents=True)
    for path in (source / "CMakeLists.txt", source / "sdkconfig.defaults", *(source / "main").glob("*")):
        if path.is_file() and path.suffix in (".c", ".h", ".txt", ".projbuild", ".defaults"):
            shutil.copyfile(path, app / path.relative_to(source))
    return app


def configure(app, directory, *, stock=False, overlay="", action="build", definitions=()):
    cmd = ["idf.py", "-C", app, "-B", directory, "-D", "IDF_TARGET=esp32",
           "-D", f"SDKCONFIG={directory / 'sdkconfig'}"]
    if not stock:
        cmd.extend(["-D", f"EXTRA_COMPONENT_DIRS={ROOT / 'components'}"])
    for setting in definitions:
        cmd.extend(["-D", setting])
    if overlay:
        override = app / "override.defaults"
        override.write_text(overlay)
        cmd.extend(["-D", f"SDKCONFIG_DEFAULTS={app / 'sdkconfig.defaults'};{override}"])
    result = subprocess.run(cmd + [action], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        raise RuntimeError(result.stdout[-3000:])
    if action == "build":
        link_map, = directory.glob("*.map")
        inputs = {Path(line[5:]).name for line in link_map.read_text().splitlines() if line.startswith("LOAD ")}
        vendor = {"libnet80211.a", "libpp.a"}
        if ("libcedarmac.a" in inputs) == stock or (inputs & vendor) != (vendor if stock else set()):
            raise RuntimeError(f"Wrong Wi-Fi libraries for {app.name} (stock={stock})")


def merge_image(directory):
    subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", "merge-bin",
                    "--output", "image.bin", "--pad-to-size", "4MB", "@flash_args"],
                   cwd=directory, stdout=subprocess.DEVNULL, check=True)
    return directory / "image.bin"


def boot_fixture(emu, image, marker):
    # Restore empty NVS and calibration partitions before each boot.
    flash = shutil.copyfile(image, image.with_name("flash.bin"))
    cmd = [emu, "--chip", "esp32", "--firmware", flash, "--net", "user,net=10.0.2.0/24",
           "--wifi-ssid", "fixture", "--wifi-auth", "open", "--wifi-password", "",
           "--wifi-fw-ap-password", "", "--log-color", "never", "--timeout", "30s",
           "--exit-on", marker]
    result = subprocess.run(cmd, cwd=image.parent, stdin=subprocess.DEVNULL, capture_output=True,
                            timeout=60, text=True, errors="replace", check=True)
    return result.stdout
