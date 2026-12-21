#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise stock defaults, aliases and ignored settings without an SDK."""
from pathlib import Path
import subprocess
import sys
import tempfile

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
coex = "CONFIG_ESP_COEX_POWER_MANAGEMENT"
enabled = header + f"#define {coex} 1\n"
assert compare(f"{coex}=y", header) == [f"{coex} requested y, effective n"]
assert compare(f"# {coex} is not set", enabled) == [f"{coex} requested n, effective y"]
assert not compare(f"{coex}=n\n{coex}=y\nCONFIG_ESP_COEX_GPIO_DEBUG=y", enabled)
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root / "config").mkdir()
    (root / "config/sdkconfig.h").write_text(enabled)
    defaults = root / "sdkconfig.defaults"
    tool = Path(__file__).resolve().parents[1] / "tools/check_wifi_config.py"
    for setting, status in (("y", 0), ("n", 1)):
        defaults.write_text(f'{coex}={setting}\nCONFIG_ESP_WIFI_SSID="fixture"\n')
        run = subprocess.run([sys.executable, tool, root, defaults], capture_output=True, text=True)
        assert run.returncode == status and "esp_wifi_coex_pwr_configure()" in run.stdout
        assert "fixture" not in run.stdout + run.stderr
        assert ("requested n, effective y" in run.stdout) == bool(status)
try:
    compare(settings, "")
except ValueError:
    pass
else:
    raise AssertionError("Missing CedarMAC build was accepted")
print("PASS  ESP-IDF Wi-Fi defaults, aliases, disabled switches and private string exclusion")
