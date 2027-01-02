#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
printf '%s\n' 'CedarMAC host tests run on this computer. For over-the-air tests on ESP32 boards, see TESTING.md.'
python3 tests/profile_test.py
python3 tests/patch_idf_test.py
python3 tests/package_test.py
python3 tests/wifi_config_test.py
python3 tests/serial_host.py
python3 tests/virtual_ap_host.py
lwip=${IDF_PATH:-../esp-idf}/components/lwip/lwip
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
base=$PWD/components/cedarmac_wpa
hardware=$PWD/components/cedarmac_hw
driver=$PWD/components/cedarmac
src=$(python3 tools/prepare_wpa.py)
cc=${CC:-cc}
read -ra extra <<< "${CFLAGS:-}"
flags=(-std=gnu17 -g -ffunction-sections -fdata-sections -fno-strict-aliasing
       -DCONFIG_CEDARMAC_RRM_MEASUREMENTS=1 -DCONFIG_CEDARMAC_MBO=1
       -DCONFIG_CEDARMAC_WDS=1 -DCONFIG_CEDARMAC_FRAGMENT=1 -DCONFIG_CEDARMAC_FRAGMENT_TX=1
       -DCONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA=1
       -DCONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP=1 "${extra[@]}"
       -I"$base/include" -I"$hardware/include" -I"$PWD/main" -I"$driver" -I"$driver/include")
upstream=(-include "$base/config.h" -I"$src" -I"$src/utils")
"$cc" "${flags[@]}" -Wall -Wextra tests/external_profile_test.c -o "$tmp/external_profile"
"$tmp/external_profile"
relay=examples/ipv4_relay/main
"$cc" -std=c11 "${extra[@]}" -Wall -Wextra -I"$relay" tests/ipv4_relay_test.c "$relay/relay.c" -o "$tmp/ipv4_relay"
"$tmp/ipv4_relay"
station=("$driver"/station.c "$driver"/candidates.c "$driver"/channel_switch.c "$driver"/roam.c "$driver"/dot11.c "$driver"/join.c
         "$driver"/rrm.c "$driver"/mbo.c "$driver"/reports.c "$driver"/measurement.c "$driver"/transition.c "$driver"/ht.c "$driver"/tx_control.c "$driver"/rx_window.c "$driver"/rx_ba.c "$driver"/tx_ba.c
         "$driver"/wds.c "$driver"/fragment.c)
mapfile -t sources < "$base/sources.txt"
(
    cd "$tmp"
    "$cc" "${flags[@]}" "${upstream[@]}" -c "${sources[@]/#/$src/}" \
        "$src"/crypto/sha{384,512}{,-internal,-kdf,-prf}.c "$src"/crypto/aes-cbc.c
    # Exercise the same SAE and OWE code as the ESP32. Keep only the
    # elliptic curve and bignum interface from the host OpenSSL backend.
    "$cc" "${flags[@]}" "${upstream[@]}" -Wno-deprecated-declarations \
        -c "$src/crypto/crypto_openssl.c" -o openssl.full
    objcopy --wildcard --keep-global-symbol='crypto_bignum_*' \
        --keep-global-symbol='crypto_ec_*' --keep-global-symbol='crypto_ecdh_*' openssl.full ec.o
    "$cc" "${flags[@]}" "${upstream[@]}" -Wall -Wextra -Wno-unused-parameter \
        -c "$base"/{personal,protect,ccmp,pmf,sae_exchange,port,esptouch_key}.c
    ar rcs cedarmac_wpa.a ./*.o
)
"$cc" "${flags[@]}" -Wall -Wextra tests/sae_test.c \
    "$tmp/cedarmac_wpa.a" -lcrypto -Wl,--gc-sections -o "$tmp/sae_test"
"$tmp/sae_test"
lwip_flags=(-Itests -I"$lwip/src/include" -I"$lwip/contrib/ports/unix/port/include")
lwip_src=("$lwip"/src/core/{def,init,inet_chksum,ip,mem,memp,netif,pbuf,raw,stats,udp}.c
          "$lwip"/src/core/ipv4/{acd,dhcp,etharp,icmp,ip4,ip4_addr,ip4_frag}.c
          "$lwip"/src/netif/ethernet.c)
"$cc" "${flags[@]}" -Wall -Wextra "${lwip_flags[@]}" \
    -DCONFIG_CEDARMAC_STA_WMM=1 tests/client_test.c "$driver"/wmm.c "${station[@]}" "${lwip_src[@]}" \
    "$tmp/cedarmac_wpa.a" -lcrypto -Wl,--gc-sections -o "$tmp/client_test"
"$tmp/client_test"
"$cc" "${flags[@]}" -Wall -Wextra "${lwip_flags[@]}" \
    tests/ibss_test.c "$driver"/{ibss,dot11,tx_control,tx_dma,wmm}.c \
    "$hardware"/{wmac,keys}.c "${lwip_src[@]}" \
    -Wl,--gc-sections -o "$tmp/ibss_test"
"$tmp/ibss_test"

"$cc" "${flags[@]}" -Wall -Wextra tests/join_test.c "${station[@]}" \
    "$tmp/cedarmac_wpa.a" -lcrypto -Wl,--gc-sections -o "$tmp/join_test"
"$tmp/join_test"

"$cc" "${flags[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_MULTI_SCAN=1 \
    tests/saved_scan_test.c "${station[@]}" "$tmp/cedarmac_wpa.a" -lcrypto -Wl,--gc-sections -o "$tmp/saved_scan"
"$tmp/saved_scan"

"$cc" "${flags[@]}" -Wall -Wextra tests/roam_test.c "${station[@]}" \
    "$tmp/cedarmac_wpa.a" -lcrypto -Wl,--gc-sections -o "$tmp/roam_test"
"$tmp/roam_test"

# Use the firmware's key programming paths with an in-memory register bank.
# Restrict ESP_PLATFORM to the two adapters. The rest stays on the host.
mkdir "$tmp/driver"
printf '%s\n' '#include "wmac.h"' 'extern wmac_t test_mac;' '#undef ESP32_WMAC' \
    '#define ESP32_WMAC (&test_mac)' > "$tmp/driver/mmio.h"
touch "$tmp/driver/sdkconfig.h"
registers=(-DESP_PLATFORM -I"$tmp/driver" -include "$tmp/driver/mmio.h")
"$cc" "${flags[@]}" "${upstream[@]}" "${registers[@]}" -c "$base/personal.c" -o "$tmp/personal_mac.o"
station_keys=("$tmp/personal_mac.o" "$hardware/keys.c")
ap_flags=(-DHOSTAPD -DCONFIG_NO_RADIUS -DCONFIG_CEDARMAC_AP_STATS=1 -DCONFIG_CEDARMAC_APSTA=1
          -DCONFIG_CEDARMAC_AP_WDS=1
          -DCONFIG_CEDARMAC_KEY_SPLIT=1 -DCONFIG_CEDARMAC_VIRTUAL_AP=1)
"$cc" "${flags[@]}" "${upstream[@]}" "${registers[@]}" "${ap_flags[@]}" \
    -c "$base/ap_auth.c" -o "$tmp/ap_auth_mac.o"
authenticator=("$src"/ap/{wpa_auth,wpa_auth_ie,wpa_auth_ft,pmksa_cache_auth}.c
               "$src"/crypto/{aes-wrap,aes-siv,aes-ctr}.c)
(
    cd "$tmp"
    "$cc" "${flags[@]}" "${upstream[@]}" -DHOSTAPD -DCONFIG_NO_RADIUS -DNEED_AP_MLME \
        -c "$base/ap_owe.c" "$src/ap/ieee802_11.c"
)
# Compare delivery with reassembly enabled and with the shipping default.
# The two protection adapters also depend on the fragment settings.
for fragments in on off; do
    profile=(-Wl,--wrap=fragment_clear)
    if [[ $fragments == off ]]; then
        profile=(-UCONFIG_CEDARMAC_FRAGMENT -UCONFIG_CEDARMAC_FRAGMENT_TX "$base"/{ccmp,protect}.c)
    fi
    "$cc" "${flags[@]}" "${upstream[@]}" "${profile[@]}" "${ap_flags[@]}" \
        -DCONFIG_CEDARMAC_AP_RELAY=1 -DCONFIG_CEDARMAC_LINK_QUALITY=1 -DCONFIG_CEDARMAC_SCAN_CONNECT=1 \
        -DCONFIG_CEDARMAC_AP_MULTICAST_UNICAST=1 -DCONFIG_CEDARMAC_AP_AIRTIME=1 \
        -DCONFIG_CEDARMAC_AP_RX_AMPDU=1 -DCONFIG_CEDARMAC_AP_TX_AMPDU=1 -DCONFIG_CEDARMAC_AP_UAPSD=1 -DCONFIG_CEDARMAC_UAPSD=1 \
        -I"$base" tests/softap_test.c "$hardware"/keys.c \
        "$driver"/softap.c "$driver"/wmm.c "$driver"/rx_dma.c "$driver"/link_quality.c "${station[@]}" \
        "$tmp"/{ap_auth_mac,ap_owe,ieee802_11}.o "${authenticator[@]}" \
        "$tmp/cedarmac_wpa.a" -lcrypto -Wl,--gc-sections,--wrap=os_get_reltime,--wrap=clock_gettime \
        -Wl,--wrap=ap_auth_start,--wrap=wmac_set_ap_key,--wrap=bip_install -o "$tmp/softap_test"
    "$tmp/softap_test"
done
"$cc" "${flags[@]}" -Wall -Wextra tests/virtual_ap_test.c "$driver"/virtual_ap.c -o "$tmp/virtual_ap"
"$tmp/virtual_ap"

"$cc" "${flags[@]}" "${upstream[@]}" -DHOSTAPD -DCONFIG_NO_RADIUS -DCONFIG_TESTING_OPTIONS \
    -I"$base" tests/personal_test.c "${station[@]}" "${station_keys[@]}" \
    "${authenticator[@]}" \
    "$tmp/cedarmac_wpa.a" -lcrypto -Wl,--gc-sections -o "$tmp/personal_test"
"$tmp/personal_test"
"$cc" "${flags[@]}" "${upstream[@]}" -I"$base" -Wall -Wextra -Wno-unused-parameter \
    tests/key_state_test.c "${station_keys[@]}" "$tmp/cedarmac_wpa.a" -lcrypto \
    -Wl,--gc-sections,--wrap=wmac_set_key -o "$tmp/key_state"
"$tmp/key_state"

for window in 8 16 32; do
    agreements=()
    if [[ $window != 8 ]]; then
        agreements=(-DCONFIG_CEDARMAC_TX_BA_MULTI=1 -DCONFIG_CEDARMAC_RX_BA_MULTI=1)
    fi
    "$cc" "${agreements[@]}" "${flags[@]}" "${upstream[@]}" -Wall -Wextra -Wno-unused-parameter \
        -DCONFIG_CEDARMAC_STA_WMM=1 -DCONFIG_CEDARMAC_TX_AMSDU=1 "$driver"/wmm.c \
        -DCONFIG_CEDARMAC_RX_BA_${window}=1 -I"$base" tests/aggregation_test.c \
        "$driver"/rx_dma.c "${station[@]}" "$tmp/cedarmac_wpa.a" -lcrypto \
        -Wl,--gc-sections,--wrap=malloc -o "$tmp/aggregation_test"
    "$tmp/aggregation_test"
done

"$cc" "${flags[@]}" -Wall -Wextra \
    tests/rx_dma_test.c "$driver"/rx_dma.c -o "$tmp/rx_dma_test"
"$tmp/rx_dma_test"
for buffers in 4 6; do
    "$cc" "${flags[@]}" -UCONFIG_CEDARMAC_WDS -Wall -Wextra -DCONFIG_CEDARMAC_STA_ONLY=1 \
        -DCONFIG_CEDARMAC_RX_BUFFERS=$buffers tests/rx_dma_test.c "$driver"/rx_dma.c -o "$tmp/rx_small"
    "$tmp/rx_small"
done

"$cc" "${flags[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_LINK_QUALITY=1 tests/link_quality_test.c \
    "$driver"/{link_quality,rx_dma,tx_control}.c -o "$tmp/link_quality_test"
"$tmp/link_quality_test"

"$cc" "${flags[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_AP_WDS=1 \
    tests/wmac_test.c "$hardware"/{wmac,keys}.c "$driver"/tx_dma.c "$driver"/tx_control.c \
    "$driver"/wmm.c -o "$tmp/wmac_test"
"$tmp/wmac_test"

"$cc" "${flags[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_APSTA=1 tests/apsta_test.c \
    "$hardware"/{wmac,keys}.c "$driver"/{tx_dma,tx_control,rx_dma,wmm}.c -o "$tmp/apsta_test"
"$tmp/apsta_test"
"$cc" "${flags[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_APSTA=1 -DCONFIG_CEDARMAC_ESPNOW=1 \
    -DCONFIG_CEDARMAC_KEY_SPLIT=1 -DCONFIG_CEDARMAC_VIRTUAL_AP=1 tests/key_split_test.c "$hardware"/keys.c \
    "$driver"/{tx_dma,tx_control,wmm}.c -o "$tmp/key_split_test"
"$tmp/key_split_test"

"$cc" "${flags[@]}" -Wall -Wextra tests/benchmark_host.c main/benchmark.c -o "$tmp/benchmark_host"
python3 tests/benchmark_test.py "$tmp/benchmark_host"

"$cc" "${flags[@]}" -Wall -Wextra tests/tx_test.c "$driver"/tx_control.c -o "$tmp/tx_test"
"$tmp/tx_test"

"$cc" "${flags[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_STA_WMM=1 tests/traffic_test.c \
    "$driver"/{traffic,wmm,tx_control}.c -o "$tmp/traffic_test"
"$tmp/traffic_test"

"$cc" "${flags[@]}" -Wall -Wextra tests/fragment_test.c "$driver"/fragment.c -o "$tmp/fragment_test"
"$tmp/fragment_test"
"$cc" "${flags[@]}" -Wall -Wextra tests/measurement_test.c "$driver"/measurement.c -o "$tmp/measurement_test"
"$tmp/measurement_test"
"$cc" "${flags[@]}" -Wall -Wextra tests/mbo_test.c "$driver"/mbo.c -o "$tmp/mbo_test"
"$tmp/mbo_test"

"$cc" "${flags[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_UAPSD=1 tests/power_save_test.c "$driver"/power_save.c -o "$tmp/power_save_test"
"$tmp/power_save_test"
"$cc" "${flags[@]}" -Wall -Wextra tests/now_window_test.c "$driver"/now_window.c -o "$tmp/now_window"
"$tmp/now_window"

# Compile against the installed IDF declarations, independent of the
# board's generated sdkconfig and private network profile.
idf=${IDF_PATH:-../esp-idf}/components
mkdir "$tmp/phy"
touch "$tmp/phy/sdkconfig.h"
# Compile against the real public Wi-Fi declarations. Omit the unrelated
# default netif helpers and FreeRTOS event loop on the host.
wifi=(-DCONFIG_IDF_TARGET_ESP32=1 -DCONFIG_SOC_WIFI_ENABLED=1
      -DESP_EVENT_H_ -D_ESP_WIFI_DEFAULT_H -I"$tmp/phy"
      -I"$idf/esp_common/include" -I"$idf/esp_event/include"
      -I"$idf/esp_wifi/include" -I"$idf/esp_wifi/include/local")
esptouch=("$driver"/{esptouch,esptouch_v2}.c "$tmp/cedarmac_wpa.a" -Wl,--gc-sections)
airkiss=(-DCONFIG_CEDARMAC_AIRKISS=1 "$driver/airkiss.c")
"$cc" "${flags[@]}" -Wall -Wextra "${wifi[@]}" tests/esptouch_test.c \
    "${airkiss[@]}" "${esptouch[@]}" -o "$tmp/esptouch_test"
"$tmp/esptouch_test"
for mode in full esptouch; do
    if [[ $mode == esptouch ]]; then airkiss=(); fi
    "$cc" "${flags[@]}" -Wall -Wextra "${wifi[@]}" -DCONFIG_CEDARMAC_SMARTCONFIG=1 \
        tests/smartconfig_test.c "$driver"/{smartconfig,rx_info}.c \
        "${airkiss[@]}" "${esptouch[@]}" -o "$tmp/smartconfig_test"
    "$tmp/smartconfig_test"
done
mkdir "$tmp/sleep"
cat > "$tmp/sleep/esp_sleep.h" <<'EOF'
#pragma once
#define RTC_DATA_ATTR
typedef enum { ESP_SLEEP_WAKEUP_TIMER = 4 } esp_sleep_source_t;
esp_err_t esp_sleep_enable_timer_wakeup(uint64_t duration);
esp_err_t esp_sleep_disable_wakeup_source(esp_sleep_source_t source);
esp_err_t esp_light_sleep_start(void);
uint32_t esp_sleep_get_wakeup_causes(void);
_Noreturn void esp_deep_sleep_start(void);
EOF
cat > "$tmp/sleep/esp_system.h" <<'EOF'
#pragma once
typedef enum { ESP_RST_DEEPSLEEP, ESP_RST_POWERON } esp_reset_reason_t;
esp_reset_reason_t esp_reset_reason(void);
EOF
"$cc" "${flags[@]}" "${wifi[@]}" -I"$tmp/sleep" -Wall -Wextra \
    tests/station_sleep_test.c main/station_sleep.c -o "$tmp/station_sleep"
"$tmp/station_sleep"
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_PROMISCUOUS=1 \
    -DCONFIG_CEDARMAC_APSTA=1 tests/promiscuous_test.c "$driver"/{promiscuous,rx_info,rx_dma}.c \
    "$hardware"/{wmac,keys}.c -pthread -Wl,--wrap=calloc -lz -o "$tmp/promiscuous"
"$tmp/promiscuous"
s2=()
for flag in "${wifi[@]}"; do
    [[ $flag == -DCONFIG_IDF_TARGET_ESP32=* ]] || s2+=("$flag")
done
"$cc" "${flags[@]}" "${s2[@]}" -Wall -Wextra -DCONFIG_IDF_TARGET_ESP32S2=1 tests/s2_test.c \
    "$driver"/{rx_info,rx_dma,tx_dma,tx_control,wmm}.c "$hardware"/{wmac,keys}.c -o "$tmp/s2_test"
"$tmp/s2_test"
"$cc" "${flags[@]}" "${s2[@]}" -Wall -Wextra -DCONFIG_IDF_TARGET_ESP32S2=1 -DCONFIG_CEDARMAC_CSI=1 \
    tests/csi_test.c "$driver"/{csi,rx_services,rx_info,rx_dma}.c \
    "$hardware"/{wmac,keys}.c -pthread -o "$tmp/csi_s2"
"$tmp/csi_s2"
for chip in S3 C3; do
    "$cc" "${flags[@]}" "${s2[@]}" -Wall -Wextra -DCONFIG_IDF_TARGET_ESP32$chip=1 tests/s3_test.c \
        "$driver"/{rx_info,rx_dma,tx_dma,tx_control,wmm}.c "$hardware"/{wmac,keys}.c -o "$tmp/s3_test"
    "$tmp/s3_test"
done
"$cc" "${flags[@]}" "${s2[@]}" -Wall -Wextra -DCONFIG_IDF_TARGET_ESP32S3=1 -DCONFIG_CEDARMAC_CSI=1 \
    tests/csi_test.c "$driver"/{csi,rx_services,rx_info,rx_dma}.c \
    "$hardware"/{wmac,keys}.c -pthread -o "$tmp/csi_s3"
"$tmp/csi_s3"
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_CSI=1 \
    tests/csi_test.c "$driver"/{csi,rx_services,rx_info,rx_dma}.c \
    "$hardware"/{wmac,keys}.c -pthread -o "$tmp/csi"
"$tmp/csi"
"$cc" "${flags[@]}" -Wall -Wextra tests/now_frame_test.c "$driver"/now_frame.c \
    -o "$tmp/now_frame"
"$tmp/now_frame"
"$cc" "${flags[@]}" -Wall -Wextra -Itools/espnow tests/espnow_monitor_test.c \
    tools/espnow/monitor.c "$driver"/now_frame.c -o "$tmp/espnow_monitor"
"$tmp/espnow_monitor"
if [[ $(uname -s) == Linux ]]; then
    "$cc" "${flags[@]}" -Wall -Wextra tools/espnow/{espnow,monitor}.c "$driver"/now_frame.c \
        -o "$tmp/espnow"
fi
for dual in "" -DCONFIG_CEDARMAC_APSTA=1; do
    "$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_ESPNOW=1 \
        ${dual:+"$dual"} tests/now_dma_test.c "$driver"/{now_frame,tx_dma,tx_control,wmm}.c \
        "$hardware"/{wmac,keys}.c -o "$tmp/now_dma"
    "$tmp/now_dma"
done
# Run the real ESP-NOW completion loop with register and clock substitutes.
echo 'typedef void *intr_handle_t;' > "$tmp/driver/esp_intr_alloc.h"
echo '#define DMA_ATTR __attribute__((aligned(4)))' > "$tmp/driver/esp_attr.h"
echo 'uint32_t esp_random(void);' > "$tmp/driver/esp_random.h"
echo 'int64_t esp_timer_get_time(void);' > "$tmp/driver/esp_timer.h"
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_ESPNOW=1 \
    -I"$tmp/driver" -include "$tmp/driver/mmio.h" tests/now_radio_test.c \
    "$driver"/{now_radio,now_frame,tx_dma,tx_control,wmm}.c "$hardware"/{wmac,keys}.c \
    -Wl,--gc-sections -o "$tmp/now_radio"
"$tmp/now_radio"
# Exercise timed waits on the same simulated register bank.
mkdir "$tmp/driver/freertos"
cat > "$tmp/driver/freertos/FreeRTOS.h" <<'EOF'
#pragma once
typedef unsigned TickType_t;
typedef int BaseType_t;
#define pdTRUE 1
#define configTICK_RATE_HZ 100
#define pdMS_TO_TICKS(ms) ((ms) / 10)
EOF
echo 'BaseType_t xTaskNotifyWait(uint32_t, uint32_t, uint32_t *, TickType_t);' > "$tmp/driver/freertos/task.h"
cat >> "$tmp/driver/esp_timer.h" <<'EOF'
typedef void *esp_timer_handle_t;
esp_err_t esp_timer_start_once(esp_timer_handle_t, uint64_t);
esp_err_t esp_timer_stop(esp_timer_handle_t);
EOF
cat >> "$tmp/driver/esp_intr_alloc.h" <<'EOF'
esp_err_t esp_intr_enable(intr_handle_t);
esp_err_t esp_intr_disable(intr_handle_t);
EOF
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_LIGHT_SLEEP=1 \
    -DCONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT=1 -I"$tmp/driver" \
    -include "$tmp/driver/mmio.h" tests/radio_wait_test.c "$driver"/radio_wait.c -o "$tmp/radio_wait"
"$tmp/radio_wait"
echo '#define ESP_LOGW(tag, ...) ((void)(tag), (void)printf(__VA_ARGS__), (void)puts(""))' > "$tmp/driver/esp_log.h"
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -I"$tmp/driver" -include stdio.h \
    -include "$tmp/driver/mmio.h" tests/rx_recycle_test.c "$driver"/{rx_recycle,rx_dma}.c -o "$tmp/rx_recycle"
"$tmp/rx_recycle"
"$cc" "${flags[@]}" -Wall -Wextra tests/ap_backlog_test.c "$driver"/ap_backlog.c -o "$tmp/ap_backlog"
"$tmp/ap_backlog"
(
    cd "$tmp"
    "$cc" "${flags[@]}" "${upstream[@]}" -c "$base/now_key.c" "$src"/crypto/{aes-wrap,aes-encblock}.c
    "$cc" "${flags[@]}" "${upstream[@]}" -c "$base/profile_key.c" "$src"/crypto/sha1-pbkdf2.c
    "$cc" "${flags[@]}" "${upstream[@]}" -c "$base/scan_auth.c"
)
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra tests/idf_profile_test.c "$driver"/idf_profile.c \
    "$tmp"/{profile_key.o,sha1-pbkdf2.o,cedarmac_wpa.a} -lcrypto -Wl,--gc-sections -o "$tmp/idf_profile"
"$tmp/idf_profile"
# Recompile the supplicant with its actual feature set and no omitted
# objects available at link time. The SAE-free variants also omit libcrypto.
for variant in noft nosae compact; do
    dir="$tmp/$variant"
    mkdir "$dir"
    features=(-DCONFIG_CEDARMAC_STA_ONLY=1 -UCONFIG_CEDARMAC_WDS
              -UCONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA -UCONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP)
    selected=("$base"/{personal,protect,ccmp,pmf,port,scan_auth}.c)
    backend=()
    if [[ $variant != nosae ]]; then features+=(-DCONFIG_CEDARMAC_STA_NO_FT=1); fi
    if [[ $variant != noft ]]; then
        features+=(-DCONFIG_CEDARMAC_STA_NO_SAE=1)
    else
        selected+=("$base/sae_exchange.c")
        backend=("$tmp/ec.o" -lcrypto)
    fi
    for file in "${sources[@]}"; do
        if [[ $variant != nosae && $file == rsn_supp/wpa_ft.c ]]; then continue; fi
        if [[ $variant != noft && ( $file == common/sae.c || $file == common/dragonfly.c ) ]]; then continue; fi
        selected+=("$src/$file")
    done
    (cd "$dir" && "$cc" "${flags[@]}" "${features[@]}" "${upstream[@]}" -c "${selected[@]}")
    "$cc" "${flags[@]}" "${features[@]}" "${wifi[@]}" -Wall -Wextra tests/compact_test.c \
        "$driver"/idf_profile.c "$dir"/*.o "$tmp"/{profile_key.o,sha1-pbkdf2.o} \
        "${backend[@]}" -Wl,--gc-sections -o "$dir/test"
    "$dir/test"
done
"$cc" "${flags[@]}" "${wifi[@]}" -c "$idf/esp_wifi/regulatory/esp_wifi_regulatory.c" -o "$tmp/domains.o"
country=("$driver"/idf_country.c "$tmp/domains.o")
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra tests/idf_scan_test.c "$driver"/{idf_scan,idf_profile}.c "${country[@]}" \
    "${station[@]}" "$tmp"/{scan_auth.o,cedarmac_wpa.a} -lcrypto -Wl,--gc-sections -o "$tmp/idf_scan"
"$tmp/idf_scan"
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra tests/idf_vendor_test.c \
    "$driver"/{idf_vendor,idf_profile,dot11}.c -Wl,--gc-sections -o "$tmp/idf_vendor"
"$tmp/idf_vendor"
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_UAPSD=1 tests/idf_stats_test.c "$driver"/idf_stats.c -o "$tmp/idf_stats"
"$tmp/idf_stats"
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_IDF_API=1 \
    -DCONFIG_CEDARMAC_STA_RECORDER=1 -DCONFIG_CEDARMAC_STA_RECORDS=8 \
    tests/recorder_test.c "$driver"/idf_recorder.c -o "$tmp/recorder"
"$tmp/recorder"
"$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_HT=1 -DCONFIG_CEDARMAC_MODEM_SLEEP=1 \
    -DCONFIG_CEDARMAC_BT_COEX=1 -DCONFIG_ESP_COEX_SW_COEXIST_ENABLE=1 -I"$idf/esp_coex/include" \
    -I"$idf/esp_hal_gpio/include" -I"$idf/esp_hal_gpio/esp32/include" -I"$idf/soc/esp32/include" \
    tests/idf_coex_test.c "$driver"/idf_coex.c \
    -DCONFIG_CEDARMAC_STA_RECORDER=1 -DCONFIG_CEDARMAC_STA_RECORDS=8 "$driver"/idf_recorder.c \
    -DCONFIG_CEDARMAC_AP_AIRTIME=1 -DCONFIG_CEDARMAC_HT40=1 -DCONFIG_CEDARMAC_IDF_API=1 -DCONFIG_CEDARMAC_AP_STATS=1 \
    -DCONFIG_CEDARMAC_AP_RELAY=1 -DCONFIG_CEDARMAC_KEY_SPLIT=1 -DCONFIG_CEDARMAC_LINK_QUALITY=1 \
    -DCONFIG_CEDARMAC_AP_WDS=1 \
    -DCONFIG_CEDARMAC_IDF_AP_START_EVENTS=1 -DCONFIG_CEDARMAC_AP_HT40=1 -DCONFIG_CEDARMAC_VIRTUAL_AP=1 \
    -DCONFIG_CEDARMAC_NVS=1 -DCONFIG_ESP_WIFI_NVS_ENABLED=1 -I"$idf/nvs_flash/include" \
    tests/idf_nvs_test.c "$driver"/idf_nvs.c \
    -DCONFIG_CEDARMAC_IBSS=1 -DCONFIG_CEDARMAC_MULTI_SCAN=1 -DCONFIG_CEDARMAC_SCAN_CONNECT=1 \
    -DCONFIG_CEDARMAC_SCAN_CACHE_ENTRIES=2 tests/idf_driver_test.c "$driver"/ibss.c \
    "$driver"/{idf_driver,idf_scan,idf_scan_cache,idf_profile,idf_vendor,idf_btm,idf_tx,idf_offchannel}.c "${station[@]}" "${country[@]}" \
    "$driver"/{now,now_frame,now_window}.c "$hardware"/{wmac,keys}.c "$tmp"/{now_key.o,aes-wrap.o,aes-encblock.o} \
    "$tmp"/{scan_auth.o,profile_key.o,sha1-pbkdf2.o,cedarmac_wpa.a} -pthread -lcrypto \
    -Wl,--gc-sections,--wrap=calloc,--wrap=free -o "$tmp/idf_driver"
"$tmp/idf_driver"
"$cc" "${flags[@]}" -UCONFIG_CEDARMAC_WDS -I"$PWD/components/esp_wifi/include" "${wifi[@]}" \
    -Wall -Wextra -DCONFIG_CEDARMAC_IDF_API=1 -DCONFIG_CEDARMAC_STA_ONLY=1 \
    -DCONFIG_CEDARMAC_HT40=1 -DCONFIG_CEDARMAC_IDF_PREFER_HT40=1 \
    -DCONFIG_CEDARMAC_RX_BUFFERS=4 \
    -DCONFIG_CEDARMAC_HT=1 -DCONFIG_CEDARMAC_MODEM_SLEEP=1 -DCONFIG_CEDARMAC_LINK_QUALITY=1 \
    tests/sta_only_test.c "$driver"/{idf_driver,idf_scan,idf_profile,idf_vendor,idf_btm,idf_sta_only}.c \
    "${station[@]}" "${country[@]}" "$tmp"/{scan_auth.o,profile_key.o,sha1-pbkdf2.o,cedarmac_wpa.a} \
    -pthread -lcrypto -Wl,--gc-sections -o "$tmp/sta_only"
"$tmp/sta_only"
for mode in -UCONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES -DCONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES=1; do
    "$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_NOW_ONLY=1 \
        -DCONFIG_CEDARMAC_ESPNOW=1 -DCONFIG_CEDARMAC_ESPNOW_TX_POLICY=1 \
        -DCONFIG_CEDARMAC_ESPNOW_STATS=1 "$mode" -I"$tmp/driver" -include "$tmp/driver/mmio.h" \
        tests/now_policy_test.c "$driver"/{now,now_radio,now_frame,now_window,tx_dma,tx_control,wmm}.c \
        "$hardware"/{wmac,keys}.c "$tmp"/{now_key.o,aes-wrap.o,aes-encblock.o,cedarmac_wpa.a} \
        -pthread -lcrypto -Wl,--gc-sections -o "$tmp/now_policy"
    "$tmp/now_policy"
done
for policy in -UCONFIG_CEDARMAC_ESPNOW_TX_POLICY -DCONFIG_CEDARMAC_ESPNOW_TX_POLICY=1; do
    "$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_NOW_ONLY=1 \
        -DCONFIG_CEDARMAC_ESPNOW_RECOVERY=1 -DCONFIG_CEDARMAC_ESPNOW_STATS=1 \
        "$policy" -I"$tmp/driver" tests/now_recovery_test.c \
        "$driver"/{now,now_visit,now_frame,now_window}.c "$hardware"/{wmac,keys}.c \
        "$tmp"/{now_key.o,aes-wrap.o,aes-encblock.o,cedarmac_wpa.a} \
        -pthread -lcrypto -Wl,--gc-sections -o "$tmp/now_recovery"
    "$tmp/now_recovery"
done
for capacity in 1 33 256; do
    "$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra -DCONFIG_CEDARMAC_NOW_ONLY=1 \
        "-DCONFIG_CEDARMAC_ESPNOW_MAX_PEERS=$capacity" tests/now_capacity_test.c \
        "$driver"/{now,now_frame,now_window}.c "$hardware"/{wmac,keys}.c \
        "$tmp"/{now_key.o,aes-wrap.o,aes-encblock.o,cedarmac_wpa.a} \
        -pthread -lcrypto -Wl,--gc-sections -o "$tmp/now_capacity"
    "$tmp/now_capacity"
done
# The shared dispatcher leaves the CSI and monitor callback parameters unused here.
"$cc" "${flags[@]}" "${wifi[@]}" -DCONFIG_CEDARMAC_ESPNOW=1 -I"$tmp/driver" \
    -Wall -Wextra -Wno-unused-parameter -c "$driver/rx_services.c" -o "$tmp/rx_services.o"
for mode in APSTA NOW_ONLY; do
    "$cc" "${flags[@]}" "${wifi[@]}" -Wall -Wextra "-DCONFIG_CEDARMAC_${mode}=1" \
        -DCONFIG_CEDARMAC_ESPNOW=1 -I"$tmp/driver" -include "$tmp/driver/mmio.h" \
        tests/now_test.c "$driver"/{now,now_frame,now_window,now_radio,rx_dma,rx_info}.c "$tmp/rx_services.o" \
        "$hardware"/{wmac,keys}.c \
        "$tmp"/{now_key.o,aes-wrap.o,aes-encblock.o,cedarmac_wpa.a} -pthread -lcrypto -Wl,--gc-sections -o "$tmp/now"
    "$tmp/now"
done
for mode in fixed modem dfs dfs-modem dfs-modem-light; do
    phy_flags=()
    if [[ $mode == dfs* ]]; then phy_flags+=(-DCONFIG_PM_ENABLE=1); fi
    if [[ $mode == *modem* ]]; then phy_flags+=(-DCONFIG_CEDARMAC_MODEM_SLEEP=1); fi
    if [[ $mode == *light ]]; then phy_flags+=(-DCONFIG_CEDARMAC_LIGHT_SLEEP=1); fi
    "$cc" "${flags[@]}" -Wall -Wextra "${phy_flags[@]}" \
        -DCONFIG_CEDARMAC_IDF_API=1 -DCONFIG_ESP_PHY_MAX_TX_POWER=16 \
        -DCONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT=1 -I"$tmp/phy" \
        -I"$idf/esp_common/include" -I"$idf/esp_pm/include" -I"$idf/esp_phy/include" \
        tests/radio_phy_test.c "$driver"/radio_phy.c -o "$tmp/phy/test"
    "$tmp/phy/test"
done
