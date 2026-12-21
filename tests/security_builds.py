#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the ESP32 Wi-Fi replacements in docs/cve-status.md from Git HEAD."""
import argparse
import json
import os
from pathlib import Path
import re
from runpy import run_path
from secrets import token_bytes
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PROFILES = {"sta": 28, "api": 37, "now": 7, "frag": 37, "smart": 38}


def check(build, profile):
    lifecycle = profile in ("api", "frag")
    smart = profile == "smart"
    api = lifecycle or smart
    station = profile != "now"
    now = profile != "sta"
    frag = profile == "frag"
    cfg = json.loads((build / "config/sdkconfig.json").read_text())
    settings = dict(IDF_TARGET="esp32", CEDARMAC_SMARTCONFIG=smart,
                    CEDARMAC_IDF_API=api, CEDARMAC_NOW_ONLY=not station,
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
    if smart:
        expected.add("crypto/aes-cbc.c")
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
                         ("esp_wifi_regulatory.c", api), ("wpa_auth.c", api), ("idf_lifecycle.c", lifecycle),
                         ("smartconfig_example.c", smart), ("esptouch_v2.c", smart), ("esptouch_key.c", smart)):
        if (name in names) != needed:
            raise ValueError(f"{profile}: unexpected compiler inputs for {name}")

    # Mirror ESP-IDF's ESP32 blob list when checking the finished images.
    image = build / "esp32-wifi-test"
    archives = {Path(line[5:]).name for line in image.with_suffix(".map").read_text().splitlines()
                if line.startswith("LOAD ")}
    required = {"libcedarmac.a", "libcedarmac_hw.a", "libcedarmac_wpa.a", "libphy.a", "librtc.a"}
    excluded = {"libcore.a", "libnet80211.a", "libpp.a", "libespnow.a",
                "libsmartconfig.a", "libmesh.a", "libwapi.a"}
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
        (now, "now_decode now_receive now_radio_receive rx_services_read"),
        # The SmartConfig example shares receive dispatch but never calls esp_now_init.
        (now and not smart, "esp_now_init"),
        (frag, "dot11_fragment fragment_receive fragment_clear"),
        (smart, "esp_smartconfig_start esp_smartconfig_stop esptouch_v2 esptouch_decrypt"),
    ):
        for symbol in group.split():
            if (symbol in symbols) != needed:
                raise ValueError(f"{profile}: expected {symbol} {'present' if needed else 'absent'}")
    print(f"PASS  {profile}: {len(hostap)} Hostap files, configuration, linker inputs and ELF symbols", flush=True)


def compile_image(project, build, jobs, defaults=(), app=None):
    cmd = ["idf.py", "-B", str(build), "-D", "IDF_TARGET=esp32", "-D", f"SDKCONFIG={build}/sdkconfig"]
    if app:
        cmd.extend(["-D", f"CEDARMAC_IDF_APP={project / app}"])
    if defaults:
        cmd.extend(["-D", "SDKCONFIG_DEFAULTS=" + ";".join(str(project / f) for f in defaults)])
    for step in (cmd + ["reconfigure"], ["ninja", "-C", str(build), "-j", str(jobs)]):
        result = subprocess.run(step, cwd=project, env=dict(os.environ, TMPDIR=str(build.parent)),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if result.returncode:
            sys.stderr.write(result.stdout)
            raise SystemExit(f"Failed to build {build.name}")


def check_stock(link_map, expected):
    # GNU ld lists the provider before references in its cross-reference table.
    table = link_map.read_text().partition("Cross Reference Table")[2]
    providers = dict(re.findall(r"^(\w+)[ \t]+(?:.*/)?(lib[\w.-]+\.a)\(", table, re.M))
    for symbol, archive in expected.items():
        if providers.get(symbol) != archive:
            raise ValueError(f"{link_map.name}: expected {archive} to provide {symbol}")
    print(f"PASS  {link_map.name} confirmed {len(expected)} stock symbol providers", flush=True)


def stock_references(work, source, jobs):
    # Copy only the SDK example sources, leaving any user settings behind.
    sdk = Path(os.environ["IDF_PATH"]) / "examples/wifi/smart_config"
    example = work / "smart_config"
    (example / "main").mkdir(parents=True)
    for name in ("CMakeLists.txt", "main/CMakeLists.txt", "main/Kconfig.projbuild", "main/smartconfig_main.c"):
        shutil.copyfile(sdk / name, example / name)
    compile_image(example, work / "idf-smart", jobs)
    check_stock(work / "idf-smart/smart_config.map", {
        "esp_smartconfig_start": "libesp_wifi.a",
        "esp_smartconfig_internal_start": "libsmartconfig.a",
        "TOUCH_v2_init_glob": "libsmartconfig.a",
    })
    compile_image(source / "tests/espnow_peer", work / "idf-now", jobs, ["sdkconfig.defaults"])
    check_stock(work / "idf-now/cedar-test-peer.map", {
        "esp_now_register_recv_cb": "libespnow.a",
        "esp_wifi_connect_internal": "libnet80211.a",
        "ieee80211_decap_amsdu": "libnet80211.a",
        "is_fragmented_pkt": "libpp.a",
        "wpa_install_key": "libwpa_supplicant.a",
        "esp_wifi_set_sta_key_internal": "libnet80211.a",
        "esp_wifi_set_ap_key_internal": "libnet80211.a",
        "ic_set_key": "libpp.a",
    })


def build_all(work, jobs, stock):
    source = work / "source"
    source.mkdir()
    rev = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    print(f"Building CedarMAC {rev} from committed files only", flush=True)
    archive = subprocess.check_output(["git", "archive", rev, "CMakeLists.txt", "cmake", "components",
                                       "main", "tests", "tools", "sdkconfig.*defaults"], cwd=ROOT)
    subprocess.run(["tar", "-xf", "-"], cwd=source, input=archive, check=True)
    if stock:
        stock_references(work, source, jobs)
    config = run_path(str(source / "tools/configure.py"))
    profile = config["Network"](b"BuildOnly", 1, "WPA2", token_bytes(32))
    (source / "wifi.local.h").write_text(config["render"]([profile]))
    (source / "now.defaults").write_text("CONFIG_CEDARMAC_ESPNOW=y\n")
    (source / "frag.defaults").write_text("CONFIG_CEDARMAC_FRAGMENT=y\nCONFIG_CEDARMAC_FRAGMENT_TX=y\n"
                                         "CONFIG_CEDARMAC_FRAGMENT_THRESHOLD=512\n")
    for profile in PROFILES:
        build = work / profile
        defaults = ["sdkconfig.defaults"]
        app = None
        if profile in ("api", "frag"):
            app = "tests/idf_lifecycle.c"
            defaults += ["sdkconfig.api.defaults", "now.defaults"]
            if profile == "frag":
                defaults.append("frag.defaults")
        elif profile == "now":
            defaults.append("sdkconfig.espnow.defaults")
        elif profile == "smart":
            app = "main/smartconfig_example.c"
            defaults.append("sdkconfig.smartconfig.defaults")
        compile_image(source, build, jobs, defaults, app)
        check(build, profile)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-j", type=int, default=4, help="parallel compiler jobs per build")
    parser.add_argument("--stock", action="store_true", help="also check two unmodified ESP-IDF link maps")
    args = parser.parse_args()
    if args.j < 1 or not os.environ.get("IDF_PATH"):
        parser.error("activate ESP-IDF first and use a positive job count")
    if os.environ.get("CEDARMAC_WPA_ARCHIVE"):
        os.environ["CEDARMAC_WPA_ARCHIVE"] = str(Path(os.environ["CEDARMAC_WPA_ARCHIVE"]).resolve())
    try:
        with tempfile.TemporaryDirectory(prefix="cedarmac-builds-") as directory:
            build_all(Path(directory), args.j, args.stock)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error)) from error
