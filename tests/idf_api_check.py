#!/usr/bin/env python3
"""Compare the configured SDK header with the CedarMAC component archive."""
import argparse
import json
import os
from pathlib import Path
import re
import shlex
import subprocess


def declared(build, sdk):
    db = json.loads((build / "compile_commands.json").read_text())
    entry = next((e for e in db if Path(e["file"]).name == "idf_wifi.c"), None)
    if not entry:
        raise SystemExit("Build with CONFIG_CEDARMAC_IDF_API=y first.")
    args = entry.get("arguments") or shlex.split(entry["command"])
    flags = [a for a in args if a.startswith(("-D", "-I"))]
    # Retain line markers to ignore other headers included by esp_wifi.h.
    source = subprocess.check_output(
        ["xtensa-esp32-elf-gcc", *flags, "-E", "-x", "c", "-"],
        input='#include "esp_wifi.h"\n', cwd=entry["directory"], text=True)
    header = (sdk / "components/esp_wifi/include/esp_wifi.h").resolve()
    active = False
    lines = []
    for line in source.splitlines():
        if m := re.match(r'^# \d+ "([^"]+)"', line):
            active = Path(m[1]).name == "esp_wifi.h" and Path(m[1]).resolve() == header
        elif active:
            lines.append(line)
    names = set(re.findall(r"\b(esp_wifi_\w+)\s*\(", "\n".join(lines)))
    if "esp_wifi_init" not in names:
        raise SystemExit("Check that IDF_PATH matches the SDK used for this build.")
    return names


def provided(build):
    # A final ELF retains only the functions the application calls.
    archive = build / "esp-idf/main/libmain.a"
    symbols = subprocess.check_output(["xtensa-esp32-elf-nm", "--defined-only", str(archive)], text=True)
    return set(re.findall(r"\bT (esp_wifi_\w+)$", symbols, re.M))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, nargs="?", default=Path("build-api"))
    parser.add_argument("--missing", action="store_true", help="list uncovered SDK declarations")
    args = parser.parse_args()
    if "IDF_PATH" not in os.environ:
        parser.error("activate ESP-IDF first")
    sdk = declared(args.build, Path(os.environ["IDF_PATH"]))
    actual = provided(args.build)
    if actual - sdk:
        raise SystemExit("Unexpected API symbols " + ", ".join(sorted(actual - sdk)))
    print(f"CedarMAC defines {len(actual)} of {len(sdk)} esp_wifi.h functions for this configuration.")
    if args.missing:
        for name in sorted(sdk - actual):
            print(name)
    # Keep the inventory usable when adding functions or updating ESP-IDF.
    doc = Path(__file__).resolve().parents[1] / "docs/api.md"
    text = doc.read_text()
    for heading, expected in (("API inventory", actual), ("Remaining gaps", sdk - actual)):
        section = text.partition(f"\n## {heading}\n")[2].partition("\n## ")[0]
        if not section:
            raise SystemExit(f"Missing {heading} in docs/api.md")
        documented = re.findall(r"`(esp_wifi_\w+)`", section)
        if len(documented) != len(set(documented)):
            raise SystemExit(f"Duplicate API name in {heading}")
        diff = expected ^ set(documented)
        if diff:
            raise SystemExit(f"Review {heading} for " + ", ".join(sorted(diff)))


if __name__ == "__main__":
    main()
