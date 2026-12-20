// SPDX-License-Identifier: MIT
#pragma once

// Keep ESP-IDF's exact structures, function signatures and events. Its
// default initializer references private OS and crypto dispatch tables
// from the vendor archives. CedarMAC calls FreeRTOS and hostap directly.
#include_next <esp_wifi.h>

#ifdef CONFIG_CEDARMAC_IDF_API
#undef WIFI_INIT_CONFIG_DEFAULT
#ifdef CONFIG_CEDARMAC_RX_BUFFERS
#define CEDARMAC_INIT_RX_BUFFERS CONFIG_CEDARMAC_RX_BUFFERS
#else
#define CEDARMAC_INIT_RX_BUFFERS 10
#endif
#ifdef CONFIG_CEDARMAC_STA_ONLY
#define CEDARMAC_INIT_CSI 0
#define CEDARMAC_INIT_NOW_KEYS 0
#else
#define CEDARMAC_INIT_CSI 1
#define CEDARMAC_INIT_NOW_KEYS 6
#endif
#ifdef __cplusplus
#define WIFI_INIT_CONFIG_DEFAULT() cedarmac_wifi_defaults()

static inline constexpr wifi_init_config_t cedarmac_wifi_defaults(void)
{
    wifi_init_config_t c = {};
    c.static_rx_buf_num = CEDARMAC_INIT_RX_BUFFERS;
    c.csi_enable = CEDARMAC_INIT_CSI;
#ifdef CONFIG_CEDARMAC_RX_AMPDU
    c.ampdu_rx_enable = 1;
#endif
#ifdef CONFIG_CEDARMAC_TX_AMPDU
    c.ampdu_tx_enable = 1;
#endif
    c.nvs_enable = WIFI_NVS_ENABLED;
    c.sta_disconnected_pm = WIFI_STA_DISCONNECTED_PM_ENABLED;
    c.espnow_max_encrypt_num = CEDARMAC_INIT_NOW_KEYS;
    c.wifi_task_stack_size = 20480;
    c.magic = WIFI_INIT_CONFIG_MAGIC;
    return c;
}
#else
// An aggregate initializer also works in static storage.
#ifdef CONFIG_CEDARMAC_RX_AMPDU
#define CEDARMAC_INIT_AMPDU_RX 1
#else
#define CEDARMAC_INIT_AMPDU_RX 0
#endif
#ifdef CONFIG_CEDARMAC_TX_AMPDU
#define CEDARMAC_INIT_AMPDU_TX 1
#else
#define CEDARMAC_INIT_AMPDU_TX 0
#endif
#define WIFI_INIT_CONFIG_DEFAULT() { \
    .static_rx_buf_num = CEDARMAC_INIT_RX_BUFFERS, .csi_enable = CEDARMAC_INIT_CSI, \
    .ampdu_rx_enable = CEDARMAC_INIT_AMPDU_RX, .ampdu_tx_enable = CEDARMAC_INIT_AMPDU_TX, \
    .nvs_enable = WIFI_NVS_ENABLED, .sta_disconnected_pm = WIFI_STA_DISCONNECTED_PM_ENABLED, \
    .espnow_max_encrypt_num = CEDARMAC_INIT_NOW_KEYS, .wifi_task_stack_size = 20480, \
    .magic = WIFI_INIT_CONFIG_MAGIC \
}
#endif
#endif
