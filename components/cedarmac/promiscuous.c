// SPDX-License-Identifier: MIT
#include "promiscuous.h"
#include "rx_dma.h"
#include "rx_info.h"
#include "esp_wifi.h"
#include <stdatomic.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_rom_crc.h"
#else
#include <zlib.h>
#endif

enum { RADIO_STOPPED, RADIO_IDLE, RADIO_MONITOR };
static atomic_uint radio;
static atomic_bool ready, pending;
static _Atomic(wifi_promiscuous_cb_t) callback;
static atomic_uint frames, controls;
static _Atomic(void (*)(void)) wake;
static bool actions;

void promiscuous_init(void (*notify)(void))
{
    actions = false;
    atomic_store(&wake, notify);
    atomic_store(&frames, WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA);
    atomic_store(&controls, 0);
    atomic_store(&callback, NULL);
    atomic_store(&radio, notify ? RADIO_IDLE : RADIO_STOPPED);
    atomic_store(&pending, false);
    atomic_store(&ready, true);
}

void promiscuous_radio(void (*notify)(void))
{
    atomic_store(&wake, notify);
    atomic_store(&radio, notify ? RADIO_IDLE : RADIO_STOPPED);
    if (!notify) {
        atomic_store(&pending, false);
        actions = false;
    }
}

void promiscuous_deinit(void)
{
    atomic_store(&ready, false);
    atomic_store(&radio, RADIO_STOPPED);
    atomic_store(&pending, false);
    atomic_store(&wake, NULL);
    atomic_store(&callback, NULL);
}

static void update(void)
{
    atomic_store(&pending, true);
    void (*notify)(void) = atomic_load(&wake);
    if (notify) {
        notify();
    }
}

bool promiscuous_enabled(void)
{
    return atomic_load(&radio) == RADIO_MONITOR;
}

void promiscuous_sync(wmac_t *mac)
{
    if (atomic_exchange(&pending, false)) {
        uint32_t mask = atomic_load(&frames);
        uint32_t subtypes = (mask & WIFI_PROMIS_FILTER_MASK_CTRL) ? atomic_load(&controls) : 0;
        bool monitor = promiscuous_enabled();
        wmac_monitor(mac, monitor || actions, monitor ? subtypes : 0);
    }
}

void promiscuous_actions(wmac_t *mac, bool on)
{
    actions = on;
    atomic_store(&pending, true);
    promiscuous_sync(mac);
}

esp_err_t esp_wifi_set_promiscuous_rx_cb(wifi_promiscuous_cb_t cb)
{
    if (!atomic_load(&ready)) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    atomic_store(&callback, cb);
    return ESP_OK;
}

esp_err_t esp_wifi_set_promiscuous(bool on)
{
    if (!atomic_load(&ready)) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    // A concurrent stop must not leave delivery armed for a restart.
    unsigned expected = on ? RADIO_IDLE : RADIO_MONITOR;
    if (atomic_compare_exchange_strong(&radio, &expected, on ? RADIO_MONITOR : RADIO_IDLE)) {
        update();
    } else if (on && expected == RADIO_STOPPED) {
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    return ESP_OK;
}

esp_err_t esp_wifi_get_promiscuous(bool *on)
{
    if (!atomic_load(&ready)) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (!on) {
        return ESP_ERR_INVALID_ARG;
    }
    *on = promiscuous_enabled();
    return ESP_OK;
}

static esp_err_t read_filter(wifi_promiscuous_filter_t *filter, const atomic_uint *source)
{
    if (!atomic_load(&ready)) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (!filter) {
        return ESP_ERR_INVALID_ARG;
    }
    filter->filter_mask = atomic_load(source);
    return ESP_OK;
}

esp_err_t esp_wifi_get_promiscuous_filter(wifi_promiscuous_filter_t *filter)
{
    return read_filter(filter, &frames);
}

esp_err_t esp_wifi_get_promiscuous_ctrl_filter(wifi_promiscuous_filter_t *filter)
{
    return read_filter(filter, &controls);
}

esp_err_t esp_wifi_set_promiscuous_filter(const wifi_promiscuous_filter_t *filter)
{
    if (!atomic_load(&ready)) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (!filter || (filter->filter_mask != WIFI_PROMIS_FILTER_MASK_ALL &&
                    (filter->filter_mask & ~0x7fu))) {
        return ESP_ERR_INVALID_ARG;
    }
    // The DMA path does not supply the original FCS on corrupt frames.
    if (filter->filter_mask != WIFI_PROMIS_FILTER_MASK_ALL &&
        (filter->filter_mask & WIFI_PROMIS_FILTER_MASK_FCSFAIL)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    atomic_store(&frames, filter->filter_mask);
    update();
    return ESP_OK;
}

esp_err_t esp_wifi_set_promiscuous_ctrl_filter(const wifi_promiscuous_filter_t *filter)
{
    if (!atomic_load(&ready)) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (!filter || (filter->filter_mask & ~WIFI_PROMIS_CTRL_FILTER_MASK_ALL)) {
        return ESP_ERR_INVALID_ARG;
    }
    atomic_store(&controls, filter->filter_mask);
    update();
    return ESP_OK;
}

static bool selected(wifi_promiscuous_pkt_type_t type, unsigned subtype, bool aggregate)
{
    uint32_t mask = atomic_load(&frames);
    if (type == WIFI_PKT_CTRL) {
        return (mask & WIFI_PROMIS_FILTER_MASK_CTRL) && subtype >= 7 &&
               (atomic_load(&controls) & (1u << (16 + subtype)));
    }
    if (type == WIFI_PKT_DATA) {
        uint32_t kinds = mask & (WIFI_PROMIS_FILTER_MASK_DATA_MPDU | WIFI_PROMIS_FILTER_MASK_DATA_AMPDU);
        if (kinds) {
            return kinds & (aggregate ? WIFI_PROMIS_FILTER_MASK_DATA_AMPDU
                                      : WIFI_PROMIS_FILTER_MASK_DATA_MPDU);
        }
    }
    return mask & (1u << type);
}

// Copy one complete frame. The receiver has already checked and removed
// its FCS. Recreate those four bytes for the ESP-IDF callback contract.
// Do not expose a decrypted frame or claim an unavailable MIC was received.
static void publish(const wifi_pkt_rx_ctrl_t *info, const uint8_t *f, size_t wire, bool stripped)
{
    static union {
        wifi_promiscuous_pkt_t packet;
        uint8_t bytes[sizeof(wifi_promiscuous_pkt_t) + 4095];
    } storage;
    wifi_promiscuous_cb_t cb = atomic_load(&callback);
    wifi_promiscuous_pkt_type_t type = (f[0] >> 2) & 3;
    unsigned subtype = f[0] >> 4;
    if (!cb || !promiscuous_enabled() || (f[0] & 3) || !selected(type, subtype, info->aggregation)) {
        return;
    }
    size_t min = type == WIFI_PKT_CTRL ? ((subtype == 12 || subtype == 13) ? 14 : 20) : 28;
    if (type != WIFI_PKT_MISC && wire < min) {
        return;
    }
    storage.packet.rx_ctrl = *info;
    if (!stripped && type != WIFI_PKT_MISC) {
        size_t n = wire - 4;
        uint8_t *out = storage.bytes + sizeof(wifi_promiscuous_pkt_t);
        memcpy(out, f, n);
#ifdef ESP_PLATFORM
        uint32_t crc = esp_rom_crc32_le(0, out, n);
#else
        uint32_t crc = crc32(0, out, n);
#endif
        for (unsigned i = 0; i < 4; ++i) {
            out[n + i] = crc >> (8 * i);
        }
        storage.packet.rx_ctrl.sig_len = wire;
    }
    cb(&storage.packet, type);
}

void promiscuous_receive(const uint8_t *bytes, size_t len, uint8_t channel, uint8_t secondary)
{
    rx_layout_t layout;
    if (!promiscuous_enabled() || !atomic_load(&callback) || !rx_layout(bytes, len, &layout)) {
        return;
    }
    wifi_pkt_rx_ctrl_t info;
    rx_info(&info, bytes, channel, secondary, layout.count);
    for (unsigned i = 0; i < layout.count; ++i) {
        const uint8_t *word = bytes + RX_PREFIX + layout.offsets[i];
        if (!word[3] && (!info.aggregation || word[4] == 0x88)) {
            publish(&info, word + 4, rx_wire_length(word), layout.stripped && (word[5] & 0x40));
        }
    }
}
