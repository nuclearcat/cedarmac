#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the public header dependencies of a prebuilt API driver."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "tools"))
from package_idf import FILES, package_guide

assert "tools/check_wifi_config.py" in FILES, "Missing ESP-IDF Wi-Fi configuration checker"
assert "components/esp_wifi/sdkconfig.rename" in FILES, "Missing ESP-IDF Wi-Fi option mappings"
guide = package_guide()
assert "/blob/main/docs/idf-compatibility.md#conditional-wi-fi-calls)" in guide
assert "/blob/main/tests/sdkconfig.coex.defaults)" in guide
assert "](#optional-classic-scheduler)" in guide
assert all(s.startswith(("#", "https://", "http://")) for s in re.findall(r"\]\(([^)]+)\)", guide))

headers = root / "components/cedarmac/include"
pending = [headers / "cedarmac.h"]
seen = set()
features = set()
while pending:
    path = pending.pop()
    if path in seen:
        continue
    seen.add(path)
    assert path.relative_to(root).as_posix() in FILES, f"Missing public header {path.name}"
    text = path.read_text()
    for name in re.findall(r'^#include "([^"]+)"', text, re.M):
        if (headers / name).is_file():
            pending.append(headers / name)
    features.update(re.findall(r'\bCONFIG_(CEDARMAC_[A-Z0-9_]+)\b', text))

# Standalone examples are mutually exclusive with the packaged IDF API.
features -= {"CEDARMAC_MONITOR", "CEDARMAC_NOW_ONLY", "CEDARMAC_SOFTAP", "CEDARMAC_APSTA"}
abi = set(re.findall(r'\b(?:CEDARMAC|LWIP)_[A-Z0-9_]+\b', (root / "cmake/abi.cmake").read_text()))
assert "LWIP_ND6_SUPPORT_STATIC_ENTRIES" in abi, "Missing optional Wi-Fi static neighbor API switch"
assert not features - abi, f"Missing public API switches in archive checks: {sorted(features - abi)}"
print(f"PASS  Prebuilt header dependencies and {len(features)} public feature switches")
