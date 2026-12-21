#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the precompiled component bundle for the cedarmac_package target."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from urllib.parse import urljoin
import zipfile


ROOT = Path(__file__).resolve().parents[1]
LIBS = ("libcedarmac.a", "libcedarmac_hw.a", "libcedarmac_wpa.a", "libcedarmac_ecc.a")
FILES = (
    "components/cedarmac/Kconfig",
    "components/cedarmac/linker.lf",
    "components/cedarmac/include/cedarmac.h",
    "components/cedarmac/include/cedarmac_ap.h",
    "components/cedarmac/include/cedarmac_ibss.h",
    "components/cedarmac/include/cedarmac_link.h",
    "components/cedarmac/include/cedarmac_mbo.h",
    "components/cedarmac/include/cedarmac_measurement.h",
    "components/cedarmac/include/cedarmac_now.h",
    "components/cedarmac/include/cedarmac_recorder.h",
    "components/cedarmac/include/cedarmac_scan.h",
    "components/cedarmac/include/cedarmac_wds.h",
    "components/cedarmac/include/neighbor.h",
    "components/esp_wifi/CMakeLists.txt",
    "components/esp_wifi/Kconfig",
    "components/esp_wifi/sdkconfig.rename",
    "components/esp_wifi/include/esp_wifi.h",
    "cmake/abi.cmake",
    "cmake/integration.cmake",
    "cmake/verify_wifi.cmake",
    "tools/patch_idf.py",
    "tools/check_wifi_config.py",
    "LICENSE",
    "NOTICE.md",
    "ESP-IDF-LICENSE.txt",
)


def package_guide():
    # The ZIP includes the integration guide, but its sibling docs and
    # example sources live in the repository. Keep local anchors intact.
    guide = (ROOT / "docs/integration.md").read_text()
    url = "https://github.com/nuclearcat/cedarmac/blob/main/docs/"
    return re.sub(r"(?<=\]\()(?!#)[^\s)]+(?=\))", lambda m: urljoin(url, m[0]), guide)


def merge(args, temp):
    # MRI uses whitespace to delimit filenames. Work with simple local
    # names even when the application or SDK path contains spaces.
    if tuple(p.name for p in args.archives) != LIBS:
        raise SystemExit("Expected only the four CedarMAC driver archives")
    for path in args.archives:
        shutil.copyfile(path, temp / path.name)
    script = ["CREATE merged.a", *("ADDLIB " + name for name in LIBS), "SAVE", "END", ""]
    subprocess.run([args.ar, "-M"], cwd=temp, input="\n".join(script), check=True, text=True)
    merged = temp / "merged.a"
    subprocess.run([args.strip, "--strip-debug", "-D", merged], check=True)
    subprocess.run([args.ar, "sD", merged], check=True)
    data = merged.read_bytes()
    for prefix in (ROOT, Path(os.environ["IDF_PATH"]), args.output.parent, Path.home()):
        if str(prefix.resolve()).encode() + b"/" in data:
            raise SystemExit("CedarMAC archive contains a local path. Check compiler path remapping.")
    return merged


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ar", required=True)
    parser.add_argument("--strip", required=True)
    parser.add_argument("--abi", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("archives", type=Path, nargs=4)
    args = parser.parse_args()
    if "CONFIG_CEDARMAC_IDF_API=y" not in args.abi.read_text().splitlines():
        parser.error("Build the API driver before packaging")
    with tempfile.TemporaryDirectory(dir=args.output.parent) as scratch:
        temp = Path(scratch)
        merged = merge(args, temp)
        stage = temp / "package"
        for name in FILES:
            (stage / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(ROOT / name, stage / name)
        driver = stage / "components/cedarmac"
        (stage / "README.md").write_text(package_guide())
        shutil.copy(ROOT / "cmake/prebuilt.cmake", driver / "CMakeLists.txt")
        shutil.copy(args.abi, driver / "cedarmac-abi.txt")
        merged.rename(driver / "libcedarmac.a")
        # Keep the ZIP free of local paths, timestamps and stale files.
        with zipfile.ZipFile(temp / "bundle.zip", "w") as bundle:
            for file in sorted(stage.rglob("*")):
                if file.is_file():
                    info = zipfile.ZipInfo(file.relative_to(stage).as_posix())
                    info.external_attr = (0o755 if file.suffix == ".py" else 0o644) << 16
                    bundle.writestr(info, file.read_bytes(), compress_type=zipfile.ZIP_DEFLATED)
        shutil.copytree(stage, args.output, dirs_exist_ok=True)
        (temp / "bundle.zip").replace(args.output.with_suffix(".zip"))
    print(f"CedarMAC components in {args.output / 'components'}")
    print(f"Portable bundle in {args.output.with_suffix('.zip')}")


if __name__ == "__main__":
    main()
