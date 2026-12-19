// SPDX-License-Identifier: MIT
// Correlate ESP-NOW delivery with the immediately preceding CSI event
// in the same radio task. Do not retain samples or print addresses.
#include "csi_check.h"
#include "esp_wifi.h"
#include <string.h>

static struct {
    unsigned size;
    uint32_t stamp;
    uint8_t source[6], dest[6];
} last;

static void measured(void *ctx, wifi_csi_info_t *info)
{
    unsigned start = info->first_word_invalid ? 4 : 0;
    bool valid = ctx == &last && info->buf && info->len > start && info->len <= 612 &&
                 !(info->len & 3) && !info->rx_ctrl.rx_state && info->rx_ctrl.sig_len &&
                 !info->hdr && !info->payload && !info->payload_len;
    bool signal = false;
    if (valid) {
        for (unsigned i = 0; i < info->len; ++i) {
            if (i < start) {
                valid &= info->buf[i] == 0;
            } else {
                signal |= info->buf[i] != 0;
            }
        }
    }
    last.size = valid && signal ? info->len : UINT16_MAX;
    last.stamp = info->rx_ctrl.timestamp;
    memcpy(last.source, info->mac, 6);
    memcpy(last.dest, info->dmac, 6);
}

unsigned test_csi_result(const esp_now_recv_info_t *rx)
{
    bool match = rx->rx_ctrl && rx->des_addr && last.stamp == rx->rx_ctrl->timestamp &&
                 !memcmp(last.source, rx->src_addr, 6) && !memcmp(last.dest, rx->des_addr, 6);
    unsigned result = match ? last.size : 0;
    last.size = 0;
    return result;
}

esp_err_t test_csi_mode(unsigned mode)
{
    if (mode > 4) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!mode) {
        return esp_wifi_set_csi(false);
    }
    wifi_csi_config_t c = {
        .lltf_en = mode != 3, .htltf_en = mode != 2, .stbc_htltf2_en = true,
        .ltf_merge_en = mode == 1, .channel_filter_en = mode == 1,
        .manu_scale = mode == 4, .shift = mode == 4 ? 1 : 0,
    };
    esp_err_t err = esp_wifi_set_csi_rx_cb(measured, &last);
    if (err == ESP_OK) {
        err = esp_wifi_set_csi_config(&c);
    }
    return err == ESP_OK ? esp_wifi_set_csi(true) : err;
}
