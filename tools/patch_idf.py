#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Install, inspect or remove CedarMAC in an ESP-IDF v6.1.1 checkout."""
import argparse
import os
from pathlib import Path
import re
import stat
import tempfile


STOCK = Path("components/esp_wifi/lib/esp32")
DISABLED = STOCK.with_name("esp32.cedarmac-disabled")
PROJECT = Path("tools/cmake/project.cmake")
ANCHOR = "    if(COMPONENT_DIRS)"
START = "    # >>> CedarMAC ESP32"
END = "    # <<< CedarMAC ESP32"


def block(path, nl):
    if any(ch in path for ch in ";\r\n[]"):
        raise ValueError("Unsupported component path for a CMake list")
    lines = [
        START,
        '    if(IDF_TARGET STREQUAL "esp32" AND NOT BOOTLOADER_BUILD)',
        '        if(COMPONENT_DIRS)',
        '            message(FATAL_ERROR "CedarMAC requires normal component discovery")',
        '        endif()',
        '        if(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../components/esp_wifi/lib/esp32")',
        '            message(FATAL_ERROR "Stock ESP32 Wi-Fi libraries reappeared. Check patch_idf.py status.")',
        '        endif()',
        f'        set(_cedarmac [=[{path}]=])',
        '        if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/components/esp_wifi/CMakeLists.txt" AND',
        '           NOT "${CMAKE_CURRENT_LIST_DIR}/components" STREQUAL "${_cedarmac}")',
        '            message(FATAL_ERROR "Project esp_wifi conflicts with the CedarMAC installation")',
        '        endif()',
        '        list(APPEND EXTRA_COMPONENT_DIRS "${_cedarmac}")',
        '    endif()',
        END, "",
    ]
    return nl.join(lines)


def installed(text, nl):
    if START not in text and END not in text:
        return None
    match = re.search(r"set\(_cedarmac \[=\[([^\r\n]+?)\]=\]\)", text)
    if (text.count(START) != 1 or text.count(END) != 1 or not match
            or block(match[1], nl) not in text):
        raise ValueError("CedarMAC patch is incomplete or edited. Refusing to overwrite it")
    return match[1]


def update(project, before, after, source, destination):
    # Prepare the edit first. A failed rename never changes project.cmake.
    with tempfile.TemporaryDirectory(dir=project.parent) as temp:
        new = Path(temp) / project.name
        new.write_bytes(after.encode())
        new.chmod(stat.S_IMODE(project.stat().st_mode))
        if project.read_bytes() != before.encode() or os.path.lexists(destination):
            raise ValueError("ESP-IDF changed during installation. Check status")
        source.rename(destination)
        try:
            new.replace(project)
        except BaseException:
            destination.rename(source)
            raise


def check_components(path):
    required = ["esp_wifi/CMakeLists.txt", "esp_wifi/include/esp_wifi.h",
                "cedarmac/CMakeLists.txt", "cedarmac/Kconfig", "cedarmac/linker.lf",
                "../cmake/integration.cmake"]
    if (path / "cedarmac/cedarmac-abi.txt").is_file():
        required.append("cedarmac/libcedarmac.a")
    else:
        required.extend(("cedarmac_hw/CMakeLists.txt", "cedarmac_wpa/CMakeLists.txt",
                         "cedarmac_ecc/CMakeLists.txt", "../tools/prepare_wpa.py"))
    for file in required:
        if not (path / file).is_file():
            raise ValueError(f"Missing CedarMAC file {path / file}")


def patch(action, idf, components):
    idf = idf.resolve(strict=True)
    project, stock, disabled = (idf / path for path in (PROJECT, STOCK, DISABLED))
    for path in (project, stock, disabled):
        if path.resolve() != path:
            raise ValueError(f"Refusing to change an SDK through a symlink at {path}")
    text = project.read_bytes().decode()
    nl = "\r\n" if "\r\n" in text else "\n"
    active = installed(text, nl)
    source, destination = (disabled, stock) if active else (stock, disabled)
    if os.path.lexists(destination) or not all((source / name).is_file()
                                              for name in ("libpp.a", "libnet80211.a")):
        raise ValueError(f"Expected original Wi-Fi archives in {source} only. "
                         f"Check {source} and {destination} before proceeding")
    if action == "status":
        if active:
            check_components(Path(active))
        return f"Installed from {active}. Stock archives in {disabled}" if active else "Stock ESP32 Wi-Fi"
    if action == "remove":
        if not active:
            return "Stock ESP32 Wi-Fi already active"
        update(project, text, text.replace(block(active, nl), ""), source, destination)
        return f"Restored stock ESP32 Wi-Fi archives to {stock}"

    path = components.resolve()
    check_components(path)
    if active:
        if active != path.as_posix():
            raise ValueError(f"Already installed from {active}. Remove it before switching")
        return f"Already installed from {active}"
    version = (project.parent / "version.cmake").read_text()
    numbers = [re.search(rf"^set\(IDF_VERSION_{key} (\d+)\)$", version, re.M)
               for key in ("MAJOR", "MINOR", "PATCH")]
    if [m[1] for m in numbers if m] != ["6", "1", "1"] or text.count(nl + ANCHOR + nl) != 1:
        raise ValueError("Expected ESP-IDF v6.1.1 with its standard component discovery")
    after = text.replace(nl + ANCHOR + nl, nl + block(path.as_posix(), nl) + ANCHOR + nl)
    update(project, text, after, source, destination)
    return f"Installed from {path}. Stock archives renamed to {disabled}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("install", "status", "remove"))
    parser.add_argument("--idf", type=Path, default=os.getenv("IDF_PATH"),
                        help="ESP-IDF checkout (defaults to IDF_PATH)")
    parser.add_argument("--components", type=Path, default=Path(__file__).resolve().parents[1] / "components",
                        help="CedarMAC source or prebuilt components directory")
    args = parser.parse_args()
    if not args.idf:
        parser.error("Activate ESP-IDF or specify --idf")
    try:
        print(patch(args.action, args.idf, args.components))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
