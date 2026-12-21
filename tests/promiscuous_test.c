// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "esp_wifi.h"
#include "promiscuous.h"
#include "rx_dma.h"
#include "rx_info.h"

static wmac_t mac;
static unsigned called[4], wakes, last;
static wifi_pkt_rx_ctrl_t last_info;
static uint8_t vector[RX_MAX_PPDU + 2];
static unsigned allocations;
static bool fail_alloc, stop_during_alloc;

void *__real_calloc(size_t count, size_t size);
void *__wrap_calloc(size_t count, size_t size)
{
    ++allocations;
    if (stop_during_alloc) {
        promiscuous_radio(NULL);
    }
    return fail_alloc ? NULL : __real_calloc(count, size);
}

static void wake(void)
{
    ++wakes;
}

static void count(void *buf, wifi_promiscuous_pkt_type_t type)
{
    const wifi_promiscuous_pkt_t *p = buf;
    assert((unsigned)type < 4 && !((uintptr_t)buf & 3));
    ++called[type];
    last_info = p->rx_ctrl;
    last = last_info.sig_len;
    assert(last_info.channel == 6 && last_info.rssi == -50 && last_info.noise_floor == -92);
    assert(last_info.timestamp == 0xeeddccbb && !last_info.rx_state);
    if (last) {
        assert(last >= 14 && ((p->payload[0] >> 2) & 3) == (unsigned)type);
        // A complete 802.11 frame with its little-endian CRC has this residue.
        assert(crc32(0, p->payload, last) == 0x2144df1c);
    }
}

static void filters(uint32_t mask, uint32_t ctrl)
{
    wifi_promiscuous_filter_t f = {.filter_mask = mask};
    assert(esp_wifi_set_promiscuous_filter(&f) == ESP_OK);
    f.filter_mask = ctrl;
    assert(esp_wifi_set_promiscuous_ctrl_filter(&f) == ESP_OK);
    assert(esp_wifi_get_promiscuous_filter(&f) == ESP_OK && f.filter_mask == mask);
    assert(esp_wifi_get_promiscuous_ctrl_filter(&f) == ESP_OK && f.filter_mask == ctrl);
    promiscuous_sync(&mac);
}

static void configuration(void)
{
    bool active;
    wifi_promiscuous_filter_t f = {0};
    assert(esp_wifi_get_promiscuous(&active) == ESP_ERR_WIFI_NOT_INIT);
    assert(esp_wifi_set_promiscuous(true) == ESP_ERR_WIFI_NOT_INIT);
    assert(esp_wifi_set_promiscuous_rx_cb(count) == ESP_ERR_WIFI_NOT_INIT);
    assert(esp_wifi_get_promiscuous_filter(&f) == ESP_ERR_WIFI_NOT_INIT);
    assert(esp_wifi_set_promiscuous_ctrl_filter(&f) == ESP_ERR_WIFI_NOT_INIT);
    wmac_configure(&mac);
    wmac_filter(&mac, (uint8_t[]){2, 1, 2, 3, 4, 5}, NULL);
    wmac_ap_filter(&mac, (uint8_t[]){2, 2, 3, 4, 5, 6});
    wmac_t before = mac;
    promiscuous_init(NULL);
    assert(esp_wifi_set_promiscuous_rx_cb(count) == ESP_OK);
    assert(esp_wifi_set_promiscuous(true) == ESP_ERR_WIFI_NOT_STARTED);
    assert(esp_wifi_set_promiscuous(false) == ESP_OK);
    promiscuous_radio(wake);
    assert(esp_wifi_get_promiscuous(&active) == ESP_OK && !active);
    assert(esp_wifi_get_promiscuous_filter(&f) == ESP_OK && f.filter_mask == 5);
    assert(esp_wifi_get_promiscuous_ctrl_filter(&f) == ESP_OK && !f.filter_mask);
    assert(esp_wifi_get_promiscuous(NULL) == ESP_ERR_INVALID_ARG);
    assert(esp_wifi_get_promiscuous_filter(NULL) == ESP_ERR_INVALID_ARG);
    assert(esp_wifi_set_promiscuous_filter(NULL) == ESP_ERR_INVALID_ARG);
    assert(esp_wifi_get_promiscuous_ctrl_filter(NULL) == ESP_ERR_INVALID_ARG);
    assert(esp_wifi_set_promiscuous_ctrl_filter(NULL) == ESP_ERR_INVALID_ARG);
    f.filter_mask = WIFI_PROMIS_FILTER_MASK_FCSFAIL;
    assert(esp_wifi_set_promiscuous_filter(&f) == ESP_ERR_NOT_SUPPORTED);
    f.filter_mask = 0x8000;
    assert(esp_wifi_set_promiscuous_filter(&f) == ESP_ERR_INVALID_ARG);
    assert(esp_wifi_set_promiscuous_ctrl_filter(&f) == ESP_ERR_INVALID_ARG);
    assert(esp_wifi_set_promiscuous_rx_cb(count) == ESP_OK);
    assert(!allocations);
    fail_alloc = true;
    assert(esp_wifi_set_promiscuous(true) == ESP_ERR_NO_MEM && !promiscuous_enabled());
    fail_alloc = false;
    assert(!wakes && esp_wifi_set_promiscuous(true) == ESP_OK && wakes == 1);
    assert(esp_wifi_get_promiscuous(&active) == ESP_OK && active);
    assert(esp_wifi_set_promiscuous(true) == ESP_OK && wakes == 1);
    assert(allocations == 2);
    promiscuous_sync(&mac);
    WMAC_REG(&before, 0xe4) = 0xf0e0;
    assert(!memcmp(&before, &mac, sizeof(mac)));
    puts("PASS  ESP-IDF monitor defaults, validation and independent RX filter bank");
}

static uint8_t *setup(void)
{
    memset(vector, 0, sizeof(vector));
    uint8_t *v = vector + 1;
    v[0] = 46;
    v[1] = 11;
    v[3] = 0x80;
    rx_info_set_noise(-92);
    v[12] = 0xbb;
    v[13] = 0xcc;
    v[14] = 0xdd;
    v[15] = 0xee;
    return v;
}

static void one(uint8_t fc, unsigned wire, unsigned flags, unsigned stripped)
{
    uint8_t *v = setup();
    uint8_t *word = v + RX_PREFIX;
    word[0] = wire;
    word[1] = wire >> 8;
    word[4] = fc;
    word[5] = flags;
    size_t len = RX_PREFIX + ((wire + 3) & ~3u) - stripped;
    promiscuous_receive(v, len, 6, 0);
}

static void basic(void)
{
    one(0x80, 48, 0, 0);
    one(0x08, 1501, 0, 0);
    one(0xd4, 14, 0, 0);
    one(0x0c, 28, 0, 0);
    assert(called[0] == 1 && !called[1] && called[2] == 1 && !called[3]);
    assert(last == 1501 && last_info.rate == 11 && !last_info.aggregation);
    filters(WIFI_PROMIS_FILTER_MASK_ALL, WIFI_PROMIS_CTRL_FILTER_MASK_ALL);
    assert(WMAC_REG(&mac, 0x104) == 0xff800000);
    for (unsigned n = 0; n < 16; ++n) {
        one(4 | (n << 4), n == 12 || n == 13 ? 14 : 20, 0, 0);
    }
    assert(called[1] == 9);
    one(0x0c, 28, 0, 0);
    assert(called[3] == 1 && !last);
    filters(WIFI_PROMIS_FILTER_MASK_CTRL, WIFI_PROMIS_CTRL_FILTER_MASK_ACK);
    assert(WMAC_REG(&mac, 0x104) == (1u << 29));
    one(0x84, 24, 0, 0);
    one(0x80, 44, 0, 0);
    one(0xc4, 14, 0, 0);
    one(0xd4, 14, 0, 0);
    assert(called[0] == 1 && called[1] == 10 && last == 14);
    filters(WIFI_PROMIS_FILTER_MASK_DATA_MPDU, 0);
    for (unsigned n = 28; n <= 4095; ++n) {
        one(0x08, n, 0, 0);
        assert(last == n);
    }
    unsigned data = called[2];
    one(0x08, 52, 0x40, 8);
    assert(called[2] == data + 1 && !last);
    one(0x08, 52, 0, 8);
    one(0x08, 27, 0, 0);
    one(0x09, 40, 0, 0);
    assert(called[2] == data + 1);
    puts("PASS  Monitor callback CRC, control subtypes, unaligned lengths and protected metadata");
}

static void aggregate(void)
{
    uint8_t *v = setup();
    v[1] = 0x40;
    v[4] = 7;
    v[7] = 0x88;
    uint8_t *p = v + RX_PREFIX;
    for (int i = 0; i < 65; ++i, p += 40) {
        p[0] = 39;
        p[4] = 0x88;
    }
    size_t len = RX_PREFIX + 40 * 64;
    unsigned data = called[2];
    promiscuous_receive(v, len, 6, 0);
    assert(called[2] == data);
    filters(WIFI_PROMIS_FILTER_MASK_DATA_AMPDU, 0);
    promiscuous_receive(v, len - 1, 6, 0);
    promiscuous_receive(v, len + 40, 6, 0);
    promiscuous_receive(NULL, len, 6, 0);
    promiscuous_receive(v, SIZE_MAX, 6, 0);
    assert(called[2] == data);
    v[RX_PREFIX + 3] = 1;
    promiscuous_receive(v, len, 6, 0);
    assert(called[2] == data + 63 && last == 39 && last_info.ampdu_cnt == 64);
    assert(last_info.aggregation && last_info.sgi && last_info.mcs == 7);
    assert(esp_wifi_set_promiscuous_rx_cb(NULL) == ESP_OK);
    promiscuous_receive(v, len, 6, 0);
    assert(esp_wifi_set_promiscuous(false) == ESP_OK);
    promiscuous_sync(&mac);
    assert(WMAC_REG(&mac, 0xe4) == 0x700f && !WMAC_REG(&mac, 0x104));
    promiscuous_actions(&mac, true);
    bool active = true;
    assert(esp_wifi_get_promiscuous(&active) == ESP_OK && !active);
    assert(WMAC_REG(&mac, 0xe4) == 0xf0e0 && !WMAC_REG(&mac, 0x104));
    promiscuous_actions(&mac, false);
    assert(WMAC_REG(&mac, 0xe4) == 0x700f);
    assert(esp_wifi_set_promiscuous_rx_cb(count) == ESP_OK);
    promiscuous_receive(v, len, 6, 0);
    assert(called[2] == data + 63);
    puts("PASS  Monitor malformed aggregates, individual member errors and callback removal");
}

static unsigned interfaces;

static void local(rx_phy_t phy, const uint8_t *frame, size_t length, size_t stripped)
{
    assert(frame && length == 32 && !stripped);
    interfaces = phy.interfaces;
}

static void disable_in_callback(void *buf, wifi_promiscuous_pkt_type_t type)
{
    assert(type == WIFI_PKT_MGMT);
    assert(esp_wifi_set_promiscuous(false) == ESP_OK);
    assert(((wifi_promiscuous_pkt_t *)buf)->rx_ctrl.sig_len == 48);
}

static void buffer_lifetime(void)
{
    assert(!promiscuous_enabled() && allocations == 2);
    filters(WIFI_PROMIS_FILTER_MASK_MGMT, 0);
    assert(esp_wifi_set_promiscuous_rx_cb(disable_in_callback) == ESP_OK);
    assert(esp_wifi_set_promiscuous(true) == ESP_OK && allocations == 3);
    one(0x80, 48, 0, 0);
    assert(!promiscuous_enabled());
    // Reuse the pending buffer until the worker sees a disable.
    assert(esp_wifi_set_promiscuous(true) == ESP_OK && allocations == 3);
    assert(esp_wifi_set_promiscuous(false) == ESP_OK);
    promiscuous_sync(&mac);
    stop_during_alloc = true;
    assert(esp_wifi_set_promiscuous(true) == ESP_ERR_WIFI_NOT_STARTED);
    stop_during_alloc = false;
    assert(!promiscuous_enabled() && allocations == 4);
    promiscuous_radio(wake);
    assert(esp_wifi_set_promiscuous(true) == ESP_OK && allocations == 5);
    puts("PASS  Callback buffer allocation failure, deferred release and stop during allocation");
}

static void isolation(void)
{
    uint8_t *v = setup();
    v[RX_PREFIX] = 32;
    for (unsigned mask = 0; mask < 16; ++mask) {
        interfaces = 0;
        v[3] = mask << 4;
        assert(rx_unpack(v, RX_PREFIX + 32, local) == !!(mask & 11));
        assert(interfaces == (mask & 3));
    }
    assert(!rx_unpack(v, RX_PREFIX + 3, local));
    wifi_pkt_rx_ctrl_t info;
    v[1] = 0x40;
    v[4] = 0x87;
    v[7] = 0x89;
    rx_info(&info, v, 6, 3, 3);
    assert(info.secondary_channel == WIFI_SECOND_CHAN_BELOW && info.cwb && info.sgi);
    assert(info.mcs == 7 && info.aggregation && info.ampdu_cnt == 3 && info.smoothing);
    rx_info(&info, v, 6, 1, 1);
    assert(info.secondary_channel == WIFI_SECOND_CHAN_ABOVE);
    rx_info_set_noise(-97);
    v[8] = 27;
    rx_info(&info, v, 6, 0, 1);
    assert(info.noise_floor == -97 && info.rssi == -50);
    assert(info.secondary_channel == WIFI_SECOND_CHAN_NONE);
    puts("PASS  Monitor-only packets never reach AP or station, HT40 sideband converted to ESP-IDF");
}

int main(void)
{
    configuration();
    basic();
    aggregate();
    buffer_lifetime();
    isolation();
    promiscuous_radio(NULL);
    assert(!promiscuous_enabled() && esp_wifi_set_promiscuous(true) == ESP_ERR_WIFI_NOT_STARTED);
    promiscuous_deinit();
    assert(!promiscuous_enabled() && esp_wifi_set_promiscuous(true) == ESP_ERR_WIFI_NOT_INIT);
    promiscuous_init(wake);
    assert(!promiscuous_enabled());
    promiscuous_deinit();
}
