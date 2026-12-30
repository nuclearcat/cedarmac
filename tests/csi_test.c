// SPDX-License-Identifier: MIT
#include "csi.h"
#include "esp_wifi.h"
#include "rx_info.h"
#include "rx_dma.h"
#include "rx_services.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#if defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32C3)
enum { FORMAT = 0x9c, OPTIONS = 0x100, FORMAT_ON = 0x08900002, FORMAT_OFF = 0x08100002,
       RSSI = 0xd5, LENGTH = 29, DAMAGE = 0 };
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
// The library adds a sample format selection and no first-word repair.
enum { FORMAT = 0xa4, OPTIONS = 0x108, FORMAT_ON = 0x08d00002, FORMAT_OFF = 0x08500002,
       RSSI = 0xd5, LENGTH = 25, DAMAGE = 0 };
#define phy_chan_filt_set rom_phy_chan_filt_set
#else
enum { FORMAT = 0x9c, OPTIONS = 0xf8, FORMAT_ON = 0x08900002, FORMAT_OFF = 0x08100002,
       RSSI = 53, LENGTH = 21, DAMAGE = 1 };
#endif

static wmac_t mac;
static unsigned updates, applied, delivered, observed;
static bool manual, filter, merge, legacy, ht, stbc;
static unsigned shift;
static wifi_csi_info_t meta;
static int8_t copy[RX_CSI_MAX];
static const uint8_t local[6] = {2,1,2,3,4,5}, sender[6] = {2,6,7,8,9,10};
static uint8_t raw[RX_DMA_MAX], original[RX_DMA_MAX];

void phy_chan_dump_cfg(int m, int s, int l, int h, int t)
{
    ++applied;
    manual = m;
    shift = s;
    legacy = l;
    ht = h;
    stbc = t;
}

void phy_chan_filt_set(int f, int m)
{
    filter = f;
    merge = m;
}

static void wake(void)
{
    ++updates;
}

static void on_csi(void *ctx, wifi_csi_info_t *info)
{
    assert(ctx == &observed && info && info->buf && info->len <= sizeof(copy));
    assert(!info->hdr && !info->payload && !info->payload_len);
    assert(info->rx_ctrl.channel == 6 && info->rx_ctrl.rssi == -43);
    assert(info->rx_ctrl.noise_floor == -97 && !memcmp(info->dmac, local, 6));
    assert(!(info->len % 4) && !((uintptr_t)info->buf & 3));
    ++observed;
    meta = *info;
    memcpy(copy, info->buf, info->len);
    // Re-enter the configuration API and edit the borrowed sample
    // copy. Neither operation may disturb the normal receiver.
    wifi_csi_config_t config;
    assert(esp_wifi_get_csi_config(&config) == ESP_OK);
    memset(info->buf, -1, info->len);
}

static void configure(void)
{
    wifi_csi_config_t c;
    assert(esp_wifi_set_csi_rx_cb(on_csi, NULL) == ESP_ERR_WIFI_NOT_INIT);
    assert(esp_wifi_get_csi_config(&c) == ESP_ERR_WIFI_NOT_INIT);
    assert(esp_wifi_set_csi_config(&c) == ESP_ERR_WIFI_NOT_INIT);
    assert(esp_wifi_set_csi(true) == ESP_ERR_WIFI_NOT_INIT);
    rx_services_init(NULL);
    assert(esp_wifi_set_csi_rx_cb(on_csi, &observed) == ESP_OK);
    assert(esp_wifi_set_csi_config(NULL) == ESP_ERR_WIFI_NOT_STARTED);
    assert(esp_wifi_set_csi(false) == ESP_ERR_WIFI_NOT_STARTED);
    rx_services_radio(wake);
    assert(!csi_enabled() && !rx_services_active());
    assert(esp_wifi_get_csi_config(NULL) == ESP_ERR_INVALID_ARG);
    assert(esp_wifi_set_csi_config(NULL) == ESP_ERR_INVALID_ARG);
    assert(esp_wifi_set_csi_config(&(wifi_csi_config_t){0}) == ESP_ERR_INVALID_ARG);
    assert(esp_wifi_get_csi_config(&c) == ESP_OK);
    assert(c.lltf_en && c.htltf_en && c.stbc_htltf2_en && c.channel_filter_en &&
           c.ltf_merge_en && !c.manu_scale && !c.dump_ack_en);
    c.shift = 16;
    assert(esp_wifi_set_csi_config(&c) == ESP_ERR_INVALID_ARG);
    c.shift = 15;
    c.manu_scale = c.dump_ack_en = true;
    c.lltf_en = c.channel_filter_en = c.ltf_merge_en = false;
    assert(esp_wifi_set_csi_config(&c) == ESP_OK);
    assert(esp_wifi_set_csi_rx_cb(on_csi, &observed) == ESP_OK);
    assert(!updates && !applied);
    WMAC_REG(&mac, FORMAT) = 0x08100002;
    WMAC_REG(&mac, OPTIONS) = 0x0500ff00;
    WMAC_REG(&mac, OPTIONS + 4) = 0x05000018;
    WMAC_REG(&mac, OPTIONS + 12) = 0x11122233;
    assert(esp_wifi_set_csi(true) == ESP_OK && esp_wifi_set_csi(true) == ESP_OK);
    assert(updates == 1 && !applied && rx_services_active());
    rx_services_sync(&mac);
    rx_services_sync(&mac);
    assert(applied == 1 && manual && shift == 15 && !legacy && ht && stbc && !filter && !merge);
    assert(WMAC_REG(&mac, FORMAT) == FORMAT_ON && WMAC_REG(&mac, OPTIONS) == 0x2500ff00 &&
           WMAC_REG(&mac, OPTIONS + 4) == 0x25000018 && WMAC_REG(&mac, OPTIONS + 12) == 0x11122233);
    csi_retune();
    rx_services_sync(&mac);
    assert(applied == 2);
    assert(esp_wifi_set_csi(false) == ESP_OK);
    rx_services_sync(&mac);
    assert(!rx_services_active() && applied == 3 && filter && merge && !manual);
    assert(WMAC_REG(&mac, FORMAT) == FORMAT_OFF && WMAC_REG(&mac, OPTIONS) == 0x0500ff00 &&
           WMAC_REG(&mac, OPTIONS + 4) == 0x05000018 && WMAC_REG(&mac, OPTIONS + 12) == 0x11122233);
    c = (wifi_csi_config_t){.lltf_en=true, .htltf_en=true, .stbc_htltf2_en=true};
    assert(esp_wifi_set_csi_config(&c) == ESP_OK && esp_wifi_set_csi(true) == ESP_OK);
    rx_services_sync(&mac);
    rx_info_set_noise(-97);
    puts("PASS  CSI settings, deferred PHY updates, ACK filters and restoration");
}

static void status(uint8_t *word, unsigned wire, unsigned removed)
{
    word[0] = wire;
    word[1] = (wire >> 8) | ((wire-removed) << 4);
    word[2] = (wire-removed) >> 4;
    word[3] = 0;
}

static void record(uint8_t *word, unsigned wire, unsigned removed, uint8_t type)
{
    status(word, wire, removed);
    uint8_t *frame = word + 4;
    frame[0] = type;
    frame[1] = removed ? 0x40 : 0;
    memcpy(frame + 4, local, 6);
    if (wire >= 20) {
        memcpy(frame + 10, sender, 6);
    }
    if (wire >= 28) {
        frame[22] = 0x50;
        frame[23] = 0xa3;
    }
}

static size_t make(unsigned size, bool damaged, unsigned removed)
{
    memset(raw, 0, sizeof(raw));
    raw[0] = RSSI;
    raw[1] = (size > 128 ? 0x40 : 0) | 11;
    raw[3] = 0x10;
    raw[LENGTH] = size;
    raw[LENGTH + 1] = size >> 8;
    uint8_t *samples = raw + RX_PREFIX;
    memset(samples, 0x75, size);
    unsigned padded = (size + 3) & ~3u;
    unsigned wire = 59 + removed;
    record(samples + padded, wire, removed, 0x08);
    if (damaged && DAMAGE) {
        status(samples, wire, removed);
        samples[padded + 1] &= 15;
        samples[padded + 2] = 0;
        samples[padded + 3] = 0x99;
    }
    return RX_PREFIX + padded + 60;
}

static void deliver(rx_phy_t phy, const uint8_t *frame, size_t n, size_t stripped)
{
    assert(phy.interfaces == 1 && (frame[0] == 0x08 || frame[0] == 0x88));
    assert(n == 59 && stripped == ((frame[1] & 0x40) ? 8 : 0));
    assert(!memcmp(frame + 10, sender, 6));
    ++delivered;
}

static void singles(void)
{
    const unsigned lengths[] = {124,126,128,242,252,256,376,380,384,612};
    for (size_t i = 0; i < sizeof(lengths)/sizeof(*lengths); ++i) {
        for (unsigned flags = 0; flags < 4; ++flags) {
            bool damaged = DAMAGE && (flags & 1);
            unsigned removed = flags & 2 ? 8 : 0;
            unsigned size = lengths[i];
            size_t n = make(size, damaged, removed);
            uint8_t *p = raw;
            unsigned before = observed;
            rx_services_read(&p, &n, 6, 0);
            assert(p == raw + ((size + 3) & ~3u) && n == RX_PREFIX + 60);
            assert(observed == before + 1 && meta.first_word_invalid == damaged);
            assert(meta.len == ((size + 3) & ~3u) && meta.rx_seq == 0xa35);
            assert(!memcmp(meta.mac, sender, 6) && meta.rx_ctrl.sig_len == 59 + removed);
            for (unsigned k = 0; k < meta.len; ++k) {
                assert(copy[k] == ((damaged && k < 4) || k >= size ? 0 : 0x75));
            }
            assert(rx_unpack(p, n, deliver));
            assert(delivered == observed);
        }
    }
    puts("PASS  CSI shapes through HT40 STBC, damaged first word and normal clear and CCMP frames");
}

static void aggregate(void)
{
    size_t n = make(256, true, 8);
    raw[7] = 8;
    raw[RX_PREFIX + 256 + 4] = 0x88;
    record(raw + n, 59, 0, 0x88);
    n += 60;
    uint8_t *p = raw;
    unsigned before = observed;
    rx_services_read(&p, &n, 6, 3);
    assert(observed == before + 1 && meta.rx_ctrl.ampdu_cnt == 2 && meta.rx_ctrl.aggregation);
    assert(meta.rx_ctrl.secondary_channel == WIFI_SECOND_CHAN_BELOW);
    assert(rx_unpack(p, n, deliver) && delivered == before + 2);
    // An incomplete second MPDU must invalidate the measurement.
    n = make(256, true, 8);
    raw[7] = 8;
    raw[RX_PREFIX + 256 + 4] = 0x88;
    record(raw + n, 59, 0, 0x88);
    n += 59;
    p = raw;
    rx_services_read(&p, &n, 6, 3);
    assert(observed == before + 1 && !rx_unpack(p, n, deliver));
    puts("PASS  CSI reports one measurement for a complete aggregate and checks every member");
}

static void dma_chain(void)
{
    make(RX_CSI_MAX, false, 0);
    raw[7] = 8 | 16;
    raw[4] = 0x84;
    for (unsigned i = 0; i < 8; ++i) {
        record(raw + RX_PREFIX + RX_CSI_MAX + i * 1024, 1024, 0, 0x88);
    }
    // Start in the last slot, so only one descriptor precedes the wrap.
    rx_queue_t q;
    rx_queue_init(&q);
    rx_rearm(&q, RX_POOL - 1);
    mac_desc_t *last = q.head;
    unsigned count = 0;
    for (size_t pos = 0; pos < RX_DMA_MAX; ) {
        size_t used = RX_DMA_MAX - pos;
        if (used > RX_BUFFER_SIZE) {
            used = RX_BUFFER_SIZE;
        }
        ++count;
        memcpy(last->buffer, raw + pos, used);
        last->control = dma_counts(RX_BUFFER_SIZE, used) | DMA_OWNED;
        pos += used;
        if (pos < RX_DMA_MAX) {
            last = last->next;
        }
    }
    last->control |= DMA_END;
    size_t n;
    uint8_t *p;
    unsigned before = observed;
    assert(rx_collect(&q, &p, &n) == count && p == q.head->buffer && n == RX_DMA_MAX);
    rx_services_read(&p, &n, 6, 1);
    assert(observed == before + 1 && meta.len == 612 && meta.rx_ctrl.ampdu_cnt == 8);
    assert(meta.rx_ctrl.cwb && meta.rx_ctrl.stbc && meta.rx_ctrl.mcs == 4);
    assert(n == RX_MAX_PPDU && !memcmp(p + RX_PREFIX, raw + RX_PREFIX + RX_CSI_MAX, 8192));
    last->control += 1u << 12;
    assert(rx_collect(&q, &p, &n) == count && !p && !n);
    puts("PASS  CSI normalizes a wrapped maximum DMA completion without touching payload");
}

static void controls(void)
{
    unsigned before = observed;
    for (unsigned i = 0; i < 2; ++i) {
        wifi_csi_config_t c = {.lltf_en = true, .dump_ack_en = i};
        assert(esp_wifi_set_csi_config(&c) == ESP_OK);
        rx_services_sync(&mac);
        make(128, false, 0);
        uint8_t *p = raw;
        record(raw + RX_PREFIX + 128, 14, 0, 0xd4);
        size_t n = RX_PREFIX + 128 + 16;
        rx_services_read(&p, &n, 6, 0);
        assert(observed == before + i);
    }
    assert(meta.rx_seq == UINT16_MAX && !memcmp(meta.mac, (uint8_t[6]){0}, 6));
    assert(meta.rx_ctrl.sig_len == 14);
    puts("PASS  CSI ACK opt-in, absent transmitter address and control frame sequence");
}

static void malformed(void)
{
    unsigned before = observed;
    size_t end = make(256, true, 0);
    memcpy(original, raw, end);
    for (size_t pos = 0; pos < end; ++pos) {
        memcpy(raw, original, end);
        uint8_t *p = raw;
        size_t n = pos;
        rx_services_read(&p, &n, 6, 0);
        assert(observed == before && !rx_unpack(p, n, deliver));
    }
    for (unsigned i = 0; i < 1024; ++i) {
        if (i == 256 || i == 254) {
            continue;
        }
        memcpy(raw, original, end);
        raw[LENGTH] = i;
        raw[LENGTH + 1] = i >> 8;
        uint8_t *p = raw;
        size_t n = end;
        rx_services_read(&p, &n, 6, 0);
        assert(observed == before);
    }
    size_t n = make(128, true, 0);
    raw[RX_PREFIX + 128] ^= 1;
    uint8_t *p = raw;
    rx_services_read(&p, &n, 6, 0);
    assert(!p && !n && observed == before);
    n = make(128, true, 0);
    raw[RX_PREFIX + (DAMAGE ? 0 : 128) + 3] = 1;
    p = raw;
    rx_services_read(&p, &n, 6, 0);
    assert(observed == before && !rx_unpack(p, n, deliver));
    puts("PASS  CSI truncations, inconsistent lengths, invalid completion and missing status");
}

static void inactive(void)
{
    unsigned before = observed;
    for (unsigned k = 0; k < 3; ++k) {
        uint8_t *p = raw;
        size_t n = make(k == 0 ? 0 : 128, k != 0, 0);
        if (k == 1) {
            assert(esp_wifi_set_csi_rx_cb(NULL, NULL) == ESP_OK);
        } else if (k == 2) {
            assert(esp_wifi_set_csi_rx_cb(on_csi, &observed) == ESP_OK);
            assert(esp_wifi_set_csi(false) == ESP_OK);
            rx_services_sync(&mac);
        }
        rx_services_read(&p, &n, 6, 0);
        assert(observed == before && rx_unpack(p, n, deliver));
    }
    puts("PASS  CSI-free packets and pending DMA completions across unregister and disable");
}

int main(void)
{
    configure();
    singles();
    aggregate();
    dma_chain();
    controls();
    malformed();
    inactive();
    rx_services_radio(NULL);
    assert(!rx_services_active() && esp_wifi_set_csi(true) == ESP_ERR_WIFI_NOT_STARTED);
    rx_services_deinit();
    assert(!rx_services_active() && esp_wifi_set_csi(true) == ESP_ERR_WIFI_NOT_INIT);
    rx_services_init(wake);
    assert(!rx_services_active());
    rx_services_deinit();
}
