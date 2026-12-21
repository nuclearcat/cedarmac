#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Rebuild the four Wi-Fi configurations in docs/cve-status.md from Git HEAD."""
import argparse
import json
import os
from pathlib import Path
from runpy import run_path
from secrets import token_bytes
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PROFILES = {"sta": 28, "api": 37, "now": 7, "frag": 37}


def check(build, profile):
    api = profile in ("api", "frag")
    station = profile != "now"
    now = profile != "sta"
    frag = profile == "frag"
    cfg = json.loads((build / "config/sdkconfig.json").read_text())
    settings = dict(IDF_TARGET="esp32", LWIP_DNS_MAX_HOST_IP=1, BT_ENABLED=False,
                    CEDARMAC_SMARTCONFIG=False, CEDARMAC_IDF_API=api, CEDARMAC_NOW_ONLY=not station,
                    CEDARMAC_ESPNOW=now, CEDARMAC_FRAGMENT=frag, CEDARMAC_FRAGMENT_TX=frag)
    if frag:
        settings["CEDARMAC_FRAGMENT_THRESHOLD"] = 512
    for key, needed in settings.items():
        if cfg.get(key, False) != needed:
            raise ValueError(f"{profile} requires CONFIG_{key}={needed}")

    entries = json.loads((build / "compile_commands.json").read_text())
    files = {Path(item["file"]) for item in entries}
    source = Path(json.loads((build / "project_description.json").read_text())["project_path"])
    upstream = source / ".deps/wpa_supplicant-2.12.2/src"
    hostap = {p.relative_to(upstream).as_posix() for p in files if p.is_relative_to(upstream)}
    expected = set((source / "components/cedarmac_wpa/sources.txt").read_text().splitlines())
    if not station:
        expected = {"utils/common.c", "crypto/aes-internal.c", "crypto/aes-internal-enc.c",
                    "crypto/aes-internal-dec.c", "crypto/aes-unwrap.c"}
    if now:
        expected.update(("crypto/aes-wrap.c", "crypto/aes-encblock.c"))
    if api:
        expected.update(("ap/wpa_auth.c", "ap/wpa_auth_ie.c", "ap/wpa_auth_ft.c", "ap/pmksa_cache_auth.c",
                         "crypto/aes-siv.c", "crypto/aes-ctr.c", "crypto/sha1-pbkdf2.c"))
    if hostap != expected or len(hostap) != PROFILES[profile]:
        raise ValueError(f"{profile}: review {len(hostap)} Hostap sources, differences {sorted(hostap ^ expected)}")
    for item in entries:
        if (item["file"].endswith(("/wpa_auth.c", "/ap_auth.c")) and
                "-DCONFIG_NO_RADIUS" not in item["command"].split()):
            raise ValueError(f"{profile}: expected an authenticator without RADIUS")
    names = {p.name for p in files}
    for name, needed in (("crypto_mbedtls-bignum.c", station), ("crypto_mbedtls-ec.c", station),
                         ("esp_wifi_regulatory.c", api), ("wpa_auth.c", api), ("idf_lifecycle.c", api)):
        if (name in names) != needed:
            raise ValueError(f"{profile}: unexpected compiler inputs for {name}")

    # CMake checks for stock Wi-Fi archives at link time. Also confirm the
    # exclusions specific to these four example applications.
    image = build / "esp32-wifi-test"
    archives = {Path(line[5:]).name for line in image.with_suffix(".map").read_text().splitlines()
                if line.startswith("LOAD ")}
    required = {"libcedarmac.a", "libcedarmac_hw.a", "libcedarmac_wpa.a", "libphy.a", "librtc.a"}
    excluded = {"libbt.a", "libcoexist.a", "libesp_http_server.a", "libopenthread.a",
                "libespressif__esp-now.a", "libprotocomm.a", "libesp_tee.a"}
    changes = (required - archives) | (excluded & archives)
    if changes:
        raise ValueError(f"{profile}: review linker inputs {sorted(changes)}")
    output = subprocess.check_output(["xtensa-esp32-elf-nm", "--defined-only", image.with_suffix(".elf")],
                                     text=True)
    symbols = {line.split()[-1] for line in output.splitlines() if line.strip()}
    for needed, group in (
        (True, "app_main wmac_configure"),
        (station, "sta_init personal_prepare wpa_sm_rx_eapol dot11_amsdu"),
        (api, "ap_auth_create wpa_init softap_create softap_receive_phy"),
        (now, "esp_now_init now_decode now_receive now_radio_receive rx_services_read"),
        (frag, "dot11_fragment fragment_receive fragment_clear"),
        (False, "esp_smartconfig_start esp_bt_controller_init httpd_start esp_eap_client_enable"),
    ):
        for symbol in group.split():
            if (symbol in symbols) != needed:
                raise ValueError(f"{profile}: expected {symbol} {'present' if needed else 'absent'}")
    print(f"PASS  {profile}: {len(hostap)} Hostap files, configuration, linker inputs and ELF symbols", flush=True)


def build_all(work, jobs):
    source = work / "source"
    source.mkdir()
    rev = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    print(f"Building CedarMAC {rev} from committed files only", flush=True)
    archive = subprocess.check_output(["git", "archive", rev, "CMakeLists.txt", "cmake", "components",
                                       "main", "tests", "tools", "sdkconfig.*defaults"], cwd=ROOT)
    subprocess.run(["tar", "-xf", "-"], cwd=source, input=archive, check=True)
    config = run_path(str(source / "tools/configure.py"))
    profile = config["Network"](b"BuildOnly", 1, "WPA2", token_bytes(32))
    (source / "wifi.local.h").write_text(config["render"]([profile]))
    (source / "now.defaults").write_text("CONFIG_CEDARMAC_ESPNOW=y\n")
    (source / "frag.defaults").write_text("CONFIG_CEDARMAC_FRAGMENT=y\nCONFIG_CEDARMAC_FRAGMENT_TX=y\n"
                                         "CONFIG_CEDARMAC_FRAGMENT_THRESHOLD=512\n")
    for profile in PROFILES:
        build = work / profile
        defaults = ["sdkconfig.defaults"]
        cmd = ["idf.py", "-B", str(build), "-D", "IDF_TARGET=esp32", "-D", f"SDKCONFIG={build}/sdkconfig"]
        if profile in ("api", "frag"):
            cmd.extend(["-D", f"CEDARMAC_IDF_APP={source}/tests/idf_lifecycle.c"])
            defaults += ["sdkconfig.api.defaults", "now.defaults"]
            if profile == "frag":
                defaults.append("frag.defaults")
        elif profile == "now":
            defaults.append("sdkconfig.espnow.defaults")
        cmd.extend(["-D", "SDKCONFIG_DEFAULTS=" + ";".join(str(source / f) for f in defaults), "reconfigure"])
        for step in (cmd, ["ninja", "-C", str(build), "-j", str(jobs)]):
            result = subprocess.run(step, cwd=source, env=dict(os.environ, TMPDIR=str(work)),
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if result.returncode:
                sys.stderr.write(result.stdout)
                raise SystemExit(f"Failed to build {profile}")
        check(build, profile)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-j", type=int, default=4, help="parallel compiler jobs per build")
    args = parser.parse_args()
    if args.j < 1 or not os.environ.get("IDF_PATH"):
        parser.error("activate ESP-IDF first and use a positive job count")
    if os.environ.get("CEDARMAC_WPA_ARCHIVE"):
        os.environ["CEDARMAC_WPA_ARCHIVE"] = str(Path(os.environ["CEDARMAC_WPA_ARCHIVE"]).resolve())
    try:
        with tempfile.TemporaryDirectory(prefix="cedarmac-builds-") as directory:
            build_all(Path(directory), args.j)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error)) from error
