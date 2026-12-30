// SPDX-License-Identifier: MIT
#include "csi.h"
#include "esp_wifi.h"
#include "rx_dma.h"
#include "rx_info.h"
#include <stdatomic.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
static portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
static void lock(void) { portENTER_CRITICAL(&guard); }
static void unlock(void) { portEXIT_CRITICAL(&guard); }
#else
#include <pthread.h>
static pthread_mutex_t guard = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&guard); }
static void unlock(void) { pthread_mutex_unlock(&guard); }
#endif

// The ESP32 PHY exports these alongside its channel and noise controls.
extern void phy_chan_dump_cfg(int manual, int shift, int legacy, int ht, int stbc);
#ifdef CONFIG_IDF_TARGET_ESP32S2
extern void rom_phy_chan_filt_set(int filter, int merge);
#define phy_chan_filt_set rom_phy_chan_filt_set
#else
extern void phy_chan_filt_set(int filter, int merge);
#endif

static const wifi_csi_config_t defaults = {
    .lltf_en = true, .htltf_en = true, .stbc_htltf2_en = true,
    .ltf_merge_en = true, .channel_filter_en = true,
};
static atomic_bool ready, enabled, pending;
static _Atomic(void (*)(void)) wake;
static wifi_csi_config_t config;
static wifi_csi_cb_t callback;
static void *context;

void csi_init(void (*notify)(void))
{
    lock();
    atomic_store(&wake, notify);
    config = defaults;
    callback = NULL;
    context = NULL;
    atomic_store(&pending, false);
    atomic_store(&enabled, false);
    atomic_store(&ready, true);
    unlock();
}

void csi_radio(void (*notify)(void))
{
    lock();
    atomic_store(&wake, notify);
    if (!notify) {
        atomic_store(&enabled, false);
        atomic_store(&pending, false);
    }
    unlock();
}

void csi_deinit(void)
{
    lock();
    atomic_store(&ready, false);
    atomic_store(&enabled, false);
    atomic_store(&pending, false);
    atomic_store(&wake, NULL);
    callback = NULL;
    context = NULL;
    unlock();
}

bool csi_enabled(void)
{
    return atomic_load(&enabled);
}

static void update(void)
{
    atomic_store(&pending, true);
    void (*notify)(void) = atomic_load(&wake);
    if (notify) {
        notify();
    }
}

esp_err_t esp_wifi_set_csi_rx_cb(wifi_csi_cb_t cb, void *ctx)
{
    lock();
    if (!atomic_load(&ready)) {
        unlock();
        return ESP_ERR_WIFI_NOT_INIT;
    }
    callback = cb;
    context = cb ? ctx : NULL;
    unlock();
    return ESP_OK;
}

static esp_err_t radio_status(void)
{
    return !atomic_load(&ready) ? ESP_ERR_WIFI_NOT_INIT :
           !atomic_load(&wake) ? ESP_ERR_WIFI_NOT_STARTED : ESP_OK;
}

esp_err_t esp_wifi_set_csi_config(const wifi_csi_config_t *params)
{
    lock();
    esp_err_t err = radio_status();
    if (err == ESP_OK) {
        if (!params || params->shift > 15 ||
            !(params->lltf_en || params->htltf_en || params->stbc_htltf2_en)) {
            err = ESP_ERR_INVALID_ARG;
        } else {
            config = *params;
        }
    }
    unlock();
    if (err == ESP_OK && csi_enabled()) {
        update();
    }
    return err;
}

esp_err_t esp_wifi_get_csi_config(wifi_csi_config_t *out)
{
    if (!atomic_load(&ready)) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    *out = config;
    unlock();
    return ESP_OK;
}

esp_err_t esp_wifi_set_csi(bool en)
{
    lock();
    esp_err_t err = radio_status();
    bool changed = err == ESP_OK && atomic_exchange(&enabled, en) != en;
    unlock();
    if (changed) {
        update();
    }
    return err;
}

void csi_retune(void)
{
    if (csi_enabled()) {
        atomic_store(&pending, true);
    }
}

void csi_sync(wmac_t *mac)
{
    if (!atomic_exchange(&pending, false)) {
        return;
    }
    bool on = csi_enabled();
    lock();
    wifi_csi_config_t c = on ? config : defaults;
    unlock();
    // Only the radio task touches the PHY. Restore the usual channel
    // filter on disable, including after a manual scale configuration.
    wmac_csi(mac, false, false);
    phy_chan_dump_cfg(c.manu_scale, c.shift, c.lltf_en, c.htltf_en, c.stbc_htltf2_en);
    phy_chan_filt_set(c.channel_filter_en, c.ltf_merge_en);
    if (on) {
        wmac_csi(mac, true, c.dump_ack_en);
    }
}

// A receive status contains two 12-bit lengths. They may differ by
// the integrity trailer that the hardware removed after decryption.
static bool status_word(const uint8_t *word)
{
    unsigned wire = rx_wire_length(word);
    unsigned stored = (word[1] >> 4) | ((unsigned)word[2] << 4);
    return stored >= 14 && (wire == stored || wire == stored + 4 || wire == stored + 8);
}

static void report(const uint8_t *b, size_t n, int8_t *values, size_t size, bool invalid,
                   uint8_t channel, uint8_t secondary)
{
    rx_layout_t layout;
    if (!rx_layout(b, n, &layout)) {
        return;
    }
    const uint8_t *record = b + RX_PREFIX;
    const uint8_t *frame = record + 4;
    unsigned type = (frame[0] >> 2) & 3;
    bool control = type == WIFI_PKT_CTRL;
    bool short_header = control && (frame[0] == 0xc4 || frame[0] == 0xd4);
    unsigned header = control ? (short_header ? 10 : 16) : 24;
    unsigned wire = rx_wire_length(record);
    if (record[3] || (frame[0] & 3) || type == WIFI_PKT_MISC ||
        wire < header + 4 || n < RX_PREFIX + 4 + header) {
        return;
    }
    lock();
    wifi_csi_cb_t cb = callback;
    void *ctx = context;
    bool ack = config.dump_ack_en;
    unlock();
    if (!cb || !csi_enabled() || (frame[0] == 0xd4 && !ack)) {
        return;
    }
    // Report one estimate per PPDU. Never pass DMA pointers or decrypted
    // application payloads through the channel measurement callback.
    wifi_csi_info_t info = {
        .buf = values, .len = size, .first_word_invalid = invalid,
        .rx_seq = control ? UINT16_MAX : (frame[22] >> 4) | (frame[23] << 4),
    };
    rx_info(&info.rx_ctrl, b, channel, secondary, layout.count);
    info.rx_ctrl.sig_len = wire;
    memcpy(info.dmac, frame + 4, 6);
    if (!short_header) {
        memcpy(info.mac, frame + 10, 6);
    }
    cb(ctx, &info);
}

void csi_receive(uint8_t **bytes, size_t *len, uint8_t channel, uint8_t secondary)
{
    // With channel estimates enabled the DMA order is the metadata vector,
    // word-aligned samples and then the regular MPDU records. A completion
    // queued just before disable still has this layout.
    uint8_t *v = *bytes;
    if (!v || *len < RX_PREFIX || *len > RX_DMA_MAX) {
        goto drop;
    }
    unsigned raw = v[RX_CSI_LENGTH] | ((v[RX_CSI_LENGTH + 1] & 3u) << 8);
    if (!raw) {
        if (*len > RX_MAX_PPDU) {
            goto drop;
        }
        return;
    }
    size_t size = (raw + 3u) & ~3u;
    if (raw < 124 || (raw & 1) || size > RX_CSI_MAX || *len < RX_PREFIX + 4) {
        goto drop;
    }
    uint8_t *samples = v + RX_PREFIX;
    bool first = status_word(samples);
    if (*len < RX_PREFIX + size + 4 || *len - size > RX_MAX_PPDU) {
        goto drop;
    }
    uint8_t *status = samples + size;
    // On ESP32-PICO-D4 the MAC can write the status over the first
    // four bytes and leave only the wire length in the usual position.
    // ESP-IDF has no such workaround for the ESP32-S2.
#ifdef CONFIG_IDF_TARGET_ESP32S2
    bool damaged = false;
    (void)first;
#else
    bool damaged = first && rx_wire_length(status) == rx_wire_length(samples);
#endif
    if (damaged) {
        memcpy(status, samples, 4);
    } else if (!status_word(status)) {
        goto drop;
    }
    static _Alignas(4) int8_t values[RX_CSI_MAX];
    bool publish = csi_enabled();
    if (publish) {
        memcpy(values, samples, raw);
        if (damaged) {
            memset(values, 0, 4);
        }
        memset(values + raw, 0, size - raw);
    }
    // Move only the vector. Even a multi-descriptor aggregate needs
    // no second payload copy. The new view is private to the RX worker.
    memcpy(v + size, v, RX_PREFIX);
    *bytes = v + size;
    *len -= size;
    (*bytes)[RX_CSI_LENGTH] = 0;
    (*bytes)[RX_CSI_LENGTH + 1] &= ~3u;
    if (publish) {
        report(*bytes, *len, values, size, damaged, channel, secondary);
    }
    return;
drop:
    *bytes = NULL;
    *len = 0;
}
