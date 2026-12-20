#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The test never reads the application's sdkconfig or network profiles.
set -euo pipefail
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
dir=$root/build-footprint
settings=()
extra=()
if [[ ${1:-} == --m5stickc ]]; then
    dir=$dir-m5stickc
    settings+=(CONFIG_CEDARMAC_FOOTPRINT_STICKC_QUIET=y)
    shift
fi
profile=${1:?usage: build.sh [--m5stickc] profile [idf.py options and actions]}
shift
defaults=$PWD/sdkconfig.defaults
base=$profile
case "$profile" in
    stock-core1|full-core1|sta[4-9]-core1|sta10-core1|*-os-core1)
        base=${profile%-core1}
        settings+=(CONFIG_ESP_MAIN_TASK_AFFINITY_CPU1=y)
        ;;
    full-os-rx|sta*-os-rx)
        base=${profile%-rx}
        settings+=(CONFIG_CEDARMAC_RX_IRAM_OPT=y)
        ;;
esac
case "$base" in
    sta4-noft-os|sta4-nosae-os|sta4-compact-os)
        if [[ $base != sta4-nosae-os ]]; then settings+=(CONFIG_CEDARMAC_STA_NO_FT=y); fi
        if [[ $base != sta4-noft-os ]]; then settings+=(CONFIG_CEDARMAC_STA_NO_SAE=y); fi
        base=sta4-os
        ;;
esac
case "$base" in
    ap) defaults="$defaults;$PWD/sdkconfig.ap.defaults" ;;
    stock|stock-os) settings+=(CONFIG_ESP_WIFI_SOFTAP_SUPPORT=n) ;;
    full|full-os) extra=(-D "EXTRA_COMPONENT_DIRS=$root/components") ;;
    sta[4-9]|sta10|sta[4-9]-os|sta10-os|sta[4-9]-flash|sta10-flash)
        extra=(-D "EXTRA_COMPONENT_DIRS=$root/components")
        number=${base#sta}
        count=${number%%-*}
        settings+=(CONFIG_CEDARMAC_STA_ONLY=y "CONFIG_CEDARMAC_RX_BUFFERS=$count")
        ;;
    *) echo "Choose ap, stock, full or sta4 through sta10. See tests/footprint/README.md." >&2
       exit 2 ;;
esac
case "$base" in
    *-os) settings+=(CONFIG_COMPILER_OPTIMIZATION_SIZE=y) ;;
    *-flash) settings+=(CONFIG_CEDARMAC_RX_IRAM_OPT=n CONFIG_CEDARMAC_TX_IRAM_OPT=n) ;;
esac
mkdir -p "$dir"
printf '%s\n' "# Generated for $profile" "${settings[@]}" > "$dir/$profile.defaults"
if [[ $# == 0 ]]; then
    set -- build
fi
IDF_TARGET=esp32 idf.py -B "$dir/$profile" -D "SDKCONFIG=$dir/$profile.conf" \
    -D "SDKCONFIG_DEFAULTS=$defaults;$dir/$profile.defaults" "${extra[@]}" "$@"
