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

static atomic_bool ready, enabled, pending;
static _Atomic(wifi_promiscuous_cb_t) callback;
static atomic_uint frames, controls;
static void (*wake)(void);

void promiscuous_init(void (*notify)(void))
{
    wake = notify;
    atomic_store(&frames, WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA);
    atomic_store(&controls, 0);
    atomic_store(&callback, NULL);
    atomic_store(&enabled, false);
    atomic_store(&pending, false);
    atomic_store(&ready, true);
}

static void update(void)
{
    atomic_store(&pending, true);
    if (wake) {
        wake();
    }
}

bool promiscuous_enabled(void)
{
    return atomic_load(&enabled);
}

void promiscuous_sync(wmac_t *mac)
{
    if (atomic_exchange(&pending, false)) {
        uint32_t mask = atomic_load(&frames);
        uint32_t subtypes = (mask & WIFI_PROMIS_FILTER_MASK_CTRL) ? atomic_load(&controls) : 0;
        wmac_monitor(mac, promiscuous_enabled(), subtypes);
    }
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
    if (atomic_exchange(&enabled, on) != on) {
        update();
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

static unsigned length(const uint8_t *word)
{
    return word[0] | ((word[1] & 15u) << 8);
}

static size_t aligned(size_t n)
{
    return (n + 3) & ~(size_t)3;
}

void promiscuous_receive(const uint8_t *bytes, size_t len, uint8_t channel, uint8_t secondary)
{
    if (!promiscuous_enabled() || !atomic_load(&callback) || !bytes ||
        len < RX_PREFIX + 8 || len > RX_MAX_PPDU) {
        return;
    }
    const uint8_t *data = bytes + RX_PREFIX;
    size_t available = len - RX_PREFIX;
    wifi_pkt_rx_ctrl_t info;
    rx_info(&info, bytes, channel, secondary, 0);
    if (!info.aggregation) {
        unsigned wire = length(data);
        if (data[3] || wire < 8 || available > aligned(wire)) {
            return;
        }
        size_t removed = aligned(wire) - available;
        if (removed && (!(data[5] & 0x40) || (removed != 4 && removed != 8))) {
            return;
        }
        publish(&info, data + 4, wire, removed != 0);
        return;
    }
    // A monitor-only frame has no hardware key. Members received through
    // the associated interface may lack the eight-byte CCMP trailer.
    bool local = bytes[3] & 0x30;
    size_t offsets[64];
    unsigned count = 0;
    for (size_t pos = 0; pos < available; ) {
        if (count == 64 || available - pos < 30) {
            return;
        }
        const uint8_t *word = data + pos;
        size_t removed = local && (word[5] & 0x40) ? 8 : 0;
        unsigned wire = length(word);
        if (wire < 30 + removed || aligned(wire - removed) > available - pos) {
            return;
        }
        offsets[count++] = pos;
        pos += aligned(wire - removed);
    }
    info.ampdu_cnt = count;
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *word = data + offsets[i];
        if (!word[3] && word[4] == 0x88) {
            publish(&info, word + 4, length(word), local && (word[5] & 0x40));
        }
    }
}
