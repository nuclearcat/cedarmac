#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise stock defaults, aliases and ignored settings without an SDK."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_wifi_config import compare

header = """#define CONFIG_CEDARMAC_IDF_API 1
#define CONFIG_CEDARMAC_MBO 1
#define CONFIG_ESP_WIFI_MBO_SUPPORT CONFIG_CEDARMAC_MBO
#define CONFIG_ESP_WIFI_SOFTAP_SUPPORT 1
"""
settings = """CONFIG_ESP_WIFI_SSID="fixture"
CONFIG_ESP_WIFI_PASSWORD="y"
CONFIG_ESP_WIFI_MBO_SUPPORT=y
CONFIG_ESP_WIFI_DPP_SUPPORT=y
CONFIG_ESP_WIFI_NVS_ENABLED=y
CONFIG_ESP_WIFI_SOFTAP_SUPPORT=y
# CONFIG_ESP_WIFI_SOFTAP_SUPPORT is not set
CONFIG_ESP_WIFI_SLP_IRAM_OPT=n
CONFIG_UNRELATED=y
"""
assert compare(settings, header) == [
    "CONFIG_ESP_WIFI_DPP_SUPPORT requested y, effective n",
    "CONFIG_ESP_WIFI_NVS_ENABLED requested y, effective n",
    "CONFIG_ESP_WIFI_SOFTAP_SUPPORT requested n, effective y",
]
assert not compare("CONFIG_ESP_WIFI_MBO_SUPPORT=y", header)
try:
    compare(settings, "")
except ValueError:
    pass
else:
    raise AssertionError("Missing CedarMAC build was accepted")
print("PASS  ESP-IDF Wi-Fi defaults, aliases, disabled switches and private string exclusion")
