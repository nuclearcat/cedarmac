// SPDX-License-Identifier: MIT
// Model the radio clock and a backpressured application event loop.
#include "smartconfig.h"
#include "esptouch_ack.h"
#include "esptouch_vectors.h"
#ifdef CONFIG_CEDARMAC_AIRKISS
#include "airkiss_vectors.h"
#endif
#include "rx_dma.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

idf_runtime_t idf;
static int64_t now;
static unsigned posts[4], acks;
static bool monitor, busy, queue_full, fail_tune;
static smartconfig_event_got_ssid_pswd_t settings;

#define call(operation, ...) sc_command(&(idf_command_t){.op = (operation), __VA_ARGS__})

int64_t idf_clock_us(void) { return now * 1000; }
bool idf_visit_busy(void) { return busy; }
bool idf_now_busy(void) { return false; }
void idf_radio_listen(bool enable) { monitor = enable; }

#ifdef CONFIG_CEDARMAC_AIRKISS
static unsigned restored, resumed;
static bool direct;
void idf_radio_airkiss_listen(bool enable)
{
    assert(sc_airkiss_pending());
    if (enable) {
        ++resumed;
    } else {
        ++restored;
    }
}
#endif

esp_err_t idf_radio_tune(uint8_t channel)
{
    assert(sta_in_channels(idf.channels, channel));
    return fail_tune ? ESP_FAIL : ESP_OK;
}

bool sc_post(smartconfig_event_t event, const void *data, size_t size, bool log)
{
    assert(!log && event <= SC_EVENT_SEND_ACK_DONE);
    if (queue_full) {
        return false;
    }
    if (event == SC_EVENT_GOT_SSID_PSWD) {
        assert(size == sizeof(settings) && posts[SC_EVENT_FOUND_CHANNEL] > 0);
        assert(idf.current == idf.home);
        memcpy(&settings, data, size);
    } else {
        assert(!size && !data);
    }
    ++posts[event];
    return true;
}

void sc_ack_cancel(void) { acks = 0; }

bool sc_ack_poll(const sc_ack_t *ack)
{
    assert(ack->type == settings.type);
    const uint8_t *peer = settings.cellphone_ip;
#ifdef CONFIG_CEDARMAC_AIRKISS
    if (direct) {
        assert(ack->type == SC_TYPE_AIRKISS);
        peer = air_continuation + 26;
    }
#endif
    assert(ack->token == settings.token && !memcmp(ack->phone, peer, 4));
    ++acks;
    return true;
}

static void tick(int64_t ms, const uint8_t *ap)
{
    now = ms;
    sc_tick(now, ap);
}

static void frames(const uint16_t *p, size_t count, uint8_t channel, uint8_t error, bool from_ap)
{
    uint8_t b[RX_PREFIX + 1200] = {0};
    uint8_t *word = b + RX_PREFIX;
    if (from_ap) {
        memcpy(word + 4, (uint8_t[24]){8,2,0,0, 255,255,255,255,255,255, 2,0,0,0,0,1, 2,0,0,0,0,2}, 24);
    } else {
        memcpy(word + 4, (uint8_t[24]){8,1,0,0, 2,0,0,0,0,1, 2,0,0,0,0,2, 255,255,255,255,255,255}, 24);
    }
    word[3] = error;
    for (size_t i = 0; i < count; ++i) {
        unsigned wire = p[i] + 64;
        word[0] = wire;
        word[1] = wire >> 8;
        sc_receive(b, RX_PREFIX + ((wire + 3) & ~3u), channel);
    }
}

static void receive(const uint16_t *p, size_t count, uint8_t channel, uint8_t error)
{
    frames(p, count, channel, error, false);
}

static void announcement(uint8_t ap, uint8_t ds, uint8_t ht)
{
    uint8_t b[RX_PREFIX + 68] = {0};
    uint8_t *word = b + RX_PREFIX;
    uint8_t *f = word + 4;
    f[0] = 0x80;
    memset(f + 4, 255, 6);
    f[10] = f[16] = 2;
    f[15] = f[21] = ap;
    unsigned n = 36;
    if (ds) {
        memcpy(f + n, (uint8_t[]){3, 1, ds}, 3);
        n += 3;
    }
    if (ht) {
        memcpy(f + n, (uint8_t[]){61, 22, ht}, 3);
        n += 24;
    }
    word[0] = n + 4;
    sc_receive(b, RX_PREFIX + ((word[0] + 3) & ~3u), idf.current);
}

static void adjacent_channel(void)
{
    smartconfig_start_config_t cfg = SMARTCONFIG_START_CONFIG_DEFAULT();
    cfg.esp_touch_v2_enable_crypt = true;
    cfg.esp_touch_v2_key = "example-test-key";
    assert(call(IDF_SC_TYPE, .value = SC_TYPE_ESPTOUCH_V2) == ESP_OK);
    idf.channels = (1 << 5) | (1 << 6);
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    tick(0, NULL);
    assert(idf.current == 5);
    announcement(1, 6, 6);
    tick(120, NULL);
    tick(240, NULL);
    assert(idf.current == 6 && sc_stop() == ESP_OK);

    for (int down = 0; down < 2; down++) {
        memset(posts, 0, sizeof(posts));
        assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
        tick(0, NULL);
        tick(120, NULL);
        tick(240, NULL);
        assert(idf.current == 5);
        // The guide and header arrived on channel 5, but the AP uses 6.
        frames(v2_random, 12, 5, 0, down);
        tick(250, NULL);
        announcement(9, 6, 6); // Different BSSID.
        announcement(1, 5, 6); // Disagreeing primary channels.
        announcement(1, 11, 0); // Outside the active channel mask.
        tick(260, NULL);
        assert(idf.current == 5);
        announcement(1, down ? 0 : 6, down ? 6 : 0);
        assert(sc_wait(260) == 0 && idf.current == 5);
        tick(261, NULL);
        assert(idf.current == 6 && sc_wait(261) > 0);
        frames(v2_random + 12, sizeof(v2_random) / sizeof(*v2_random) - 12, 6, 0, down);
        tick(270, NULL);
        assert(posts[SC_EVENT_FOUND_CHANNEL] == 1 && posts[SC_EVENT_GOT_SSID_PSWD] == 1);
        assert(!strcmp((char *)settings.password, "only-a-test"));
        assert(sc_stop() == ESP_OK);
    }
    // A complete profile needs no further retune, even if the channel
    // event must wait for queue space.
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    tick(0, NULL);
    tick(120, NULL);
    tick(240, NULL);
    receive(v2_random, 4, 5, 0);
    announcement(1, 6, 0);
    receive(v2_random + 4, sizeof(v2_random) / sizeof(*v2_random) - 4, 5, 0);
    queue_full = true;
    tick(250, NULL);
    assert(idf.current == 5 && sc_wait(250) > 0);
    queue_full = false;
    tick(260, NULL);
    assert(idf.current == 6 && sc_stop() == ESP_OK);

    idf.mode = WIFI_MODE_APSTA;
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    tick(0, NULL);
    tick(120, NULL);
    receive(v2_random, 4, 6, 0);
    announcement(1, 5, 5);
    tick(121, NULL);
    assert(idf.current == 6 && sc_stop() == ESP_OK);
    puts("PASS SmartConfig follows the locked AP primary channel and keeps APSTA at home");
}

int main(void)
{
    smartconfig_start_config_t cfg = SMARTCONFIG_START_CONFIG_DEFAULT();
    sc_ack_t ack = {0};
    assert(call(IDF_SC_ACK_STOP) == ESP_OK);
    assert(call(IDF_SC_ACK_START, .input = &ack) == ESP_ERR_INVALID_STATE);
    assert(esp_esptouch_set_timeout(14) == ESP_ERR_INVALID_ARG);
    assert(esp_esptouch_set_timeout(15) == ESP_OK);
    assert(esp_esptouch_set_timeout(255) == ESP_OK);
    assert(esp_esptouch_set_timeout(15) == ESP_OK);
#ifndef CONFIG_CEDARMAC_AIRKISS
    assert(call(IDF_SC_TYPE, .value = SC_TYPE_AIRKISS) == ESP_ERR_NOT_SUPPORTED);
    assert(call(IDF_SC_TYPE, .value = SC_TYPE_ESPTOUCH_AIRKISS) == ESP_ERR_NOT_SUPPORTED);
#endif
    assert(call(IDF_SC_TYPE, .value = -1) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SC_START, .input = &cfg) == ESP_ERR_WIFI_NOT_STARTED);
    idf = (idf_runtime_t){.mode = WIFI_MODE_AP, .started = true, .home = 6, .current = 6,
                          .channels = (1 << 1) | (1 << 6) | (1 << 13)};
    assert(call(IDF_SC_START, .input = &cfg) == ESP_ERR_WIFI_MODE);
    idf.mode = WIFI_MODE_STA;
    busy = true;
    assert(call(IDF_SC_START, .input = &cfg) == ESP_ERR_WIFI_STATE);
    busy = false;
    idf.connected = true;
    assert(call(IDF_SC_START, .input = &cfg) == ESP_ERR_WIFI_STATE);
    idf.connected = false;
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK && monitor && idf.scanning);
    assert(call(IDF_SC_ACK_START, .input = &ack) == ESP_ERR_INVALID_STATE);
    assert(call(IDF_SC_ACK_STOP) == ESP_OK && monitor && idf.scanning);
    assert(call(IDF_SC_START, .input = &cfg) == ESP_FAIL);
    assert(call(IDF_SC_TYPE, .value = SC_TYPE_ESPTOUCH) == ESP_FAIL);
    tick(0, NULL);
    assert(idf.current == 1 && sc_wait(10) == 110);
    tick(120, NULL);
    assert(idf.current == 6);
    tick(240, NULL);
    assert(idf.current == 13 && !posts[SC_EVENT_SCAN_DONE]);
    queue_full = true;
    tick(360, NULL);
    assert(!posts[SC_EVENT_SCAN_DONE]);
    queue_full = false;
    tick(380, NULL);
    assert(posts[SC_EVENT_SCAN_DONE] == 1 && idf.current == 1);
    receive(v1_test, 4, 6, 0);
    receive(v1_test, 4, 1, 1);
    tick(381, NULL);
    assert(!posts[SC_EVENT_FOUND_CHANNEL]);
    receive(v1_test, 4, 1, 0);
    tick(382, NULL);
    assert(posts[SC_EVENT_FOUND_CHANNEL] == 1);
    queue_full = true;
    receive(v1_test + 4, sizeof(v1_test) / sizeof(*v1_test) - 4, 1, 0);
    tick(383, NULL);
    assert(!posts[SC_EVENT_GOT_SSID_PSWD] && idf.current == 6);
    queue_full = false;
    tick(403, NULL);
    assert(posts[SC_EVENT_GOT_SSID_PSWD] == 1 && !monitor && !idf.scanning);
    assert(!strcmp((char *)settings.ssid, "cedar.test"));
    ack = (sc_ack_t){.type = settings.type, .token = settings.token};
    memcpy(ack.phone, settings.cellphone_ip, 4);
    ack.phone[3] ^= 1;
    assert(call(IDF_SC_ACK_START, .input = &ack) == ESP_ERR_INVALID_ARG);
    ack.phone[3] ^= 1;
    tick(410, settings.bssid);
    assert(acks == 1);
    assert(call(IDF_SC_ACK_STOP) == ESP_OK && call(IDF_SC_ACK_STOP) == ESP_OK);
    tick(550, settings.bssid);
    assert(!acks && !posts[SC_EVENT_SEND_ACK_DONE]);
    assert(call(IDF_SC_ACK_START, .input = &ack) == ESP_OK);
    tick(600, NULL);
    tick(800, (const uint8_t[6]){2,0,0,0,0,9});
    assert(!acks);
    for (unsigned i = 0; i < 31; ++i) {
        tick(1000 + i * 100, settings.bssid);
        if (i == 10) {
            assert(call(IDF_SC_ACK_START, .input = &ack) == ESP_OK);
        }
    }
    assert(acks == 30 && posts[SC_EVENT_SEND_ACK_DONE] == 1);
    assert(call(IDF_SC_ACK_START, .input = &ack) == ESP_ERR_INVALID_STATE);
    puts("PASS SmartConfig explicit ACK stop, restart, duplicate start and stale event rejection");
    assert(call(IDF_SC_START, .input = &cfg) == ESP_FAIL);
    assert(sc_stop() == ESP_OK && sc_stop() == ESP_OK);
    puts("PASS SmartConfig station reservation, ordered events, queue retry and ACK lifetime");

    idf.mode = WIFI_MODE_APSTA;
    assert(call(IDF_SC_FAST, .value = true) == ESP_OK);
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    tick(5000, NULL);
    tick(5120, NULL);
    assert(sc_wait(5120) == 100 && idf.current == 6);
    tick(65120, NULL);
    tick(65240, NULL);
    assert(posts[SC_EVENT_SCAN_DONE] == 3 && idf.current == 6);
    assert(sc_stop() == ESP_OK);
    idf.mode = WIFI_MODE_STA;
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    tick(70000, NULL);
    assert(idf.current == 1 && sc_stop() == ESP_OK && idf.current == 6);
    fail_tune = true;
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    tick(71000, NULL);
    assert(!monitor && !sc_listening() && !idf.scanning);
    puts("PASS SmartConfig timeout, APSTA home channel, cancellation and retune failure");

    fail_tune = false;
    memset(posts, 0, sizeof(posts));
    uint8_t extra[65] = {0};
    assert(call(IDF_SC_TYPE, .value = SC_TYPE_ESPTOUCH_V2) == ESP_OK);
    cfg.esp_touch_v2_enable_crypt = true;
    assert(call(IDF_SC_START, .input = &cfg) == ESP_ERR_INVALID_ARG);
    cfg.esp_touch_v2_key = "short";
    assert(call(IDF_SC_START, .input = &cfg) == ESP_ERR_INVALID_ARG);
    char key[] = "example-test-key";
    cfg.esp_touch_v2_key = key;
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    memset(key, 0, sizeof(key)); // The driver must own its copy.
    assert(call(IDF_SC_RESERVED, .out = extra, .value = 4) == ESP_FAIL);
    for (int i = 0; i <= 3; ++i) {
        tick(72000 + i * 120, NULL);
    }
    // A normal fast dwell is shorter than the sender's four slow guides.
    for (unsigned i = 0; i < 4; ++i) {
        tick(72450 + i * 100, NULL);
        assert(idf.current == 1);
        receive(v2_random + i, 1, 1, 0);
    }
    tick(72850, NULL);
    assert(posts[SC_EVENT_FOUND_CHANNEL] == 1);
    receive(v2_random + 4, sizeof(v2_random) / sizeof(*v2_random) - 4, 1, 0);
    tick(72900, NULL);
    assert(posts[SC_EVENT_GOT_SSID_PSWD] == 1 && settings.type == SC_TYPE_ESPTOUCH_V2);
    assert(!strcmp((char *)settings.password, "only-a-test"));
    assert(call(IDF_SC_ACK_STOP) == ESP_OK);
    assert(call(IDF_SC_RESERVED, .out = extra, .value = 65) == ESP_ERR_INVALID_SIZE);
    memset(extra, 0xcc, sizeof(extra));
    assert(call(IDF_SC_RESERVED, .out = extra, .value = 3) == ESP_OK);
    assert(!memcmp(extra, "sam", 3) && extra[3] == 0xcc);
    assert(call(IDF_SC_RESERVED, .out = extra, .value = 64) == ESP_OK);
    assert(!memcmp(extra, "sample", 7) && !extra[63] && extra[64] == 0xcc);
    assert(sc_stop() == ESP_OK);
    assert(call(IDF_SC_RESERVED, .out = extra, .value = 3) == ESP_FAIL);
    puts("PASS SmartConfig v2 setup key lifetime and bounded reserved data until stop");

#ifdef CONFIG_CEDARMAC_AIRKISS
    memset(posts, 0, sizeof(posts));
    assert(call(IDF_SC_TYPE, .value = SC_TYPE_AIRKISS) == ESP_OK);
    assert(call(IDF_SC_START, .input = &cfg) == ESP_ERR_INVALID_ARG);
    cfg = (smartconfig_start_config_t)SMARTCONFIG_START_CONFIG_DEFAULT();
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    for (int i = 0; i <= 3; ++i) {
        tick(80000 + i * 120, NULL);
    }
    receive(air_psk, 4, 1, 0);
    tick(80500, NULL);
    assert(idf.current == 1 && !posts[SC_EVENT_FOUND_CHANNEL]);
    receive(air_psk + 4, sizeof(air_psk) / sizeof(*air_psk) - 4, 1, 0);
    tick(80501, NULL);
    assert(posts[SC_EVENT_FOUND_CHANNEL] == 1);
    assert(posts[SC_EVENT_GOT_SSID_PSWD] == 1 && settings.type == SC_TYPE_AIRKISS);
    assert(settings.token == 63 && !strcmp((char *)settings.ssid, "fixture"));
    assert(!strcmp((char *)settings.password, "only-a-test"));
    assert(call(IDF_SC_RESERVED, .out = extra, .value = 3) == ESP_FAIL);
    tick(80600, (const uint8_t[6]){2,0,0,0,0,9});
    assert(!acks && sc_airkiss_pending());
    sc_airkiss_reply_to(air_continuation, sizeof(air_continuation), (const uint8_t[6]){2,0,0,0,0,9});
    for (size_t i = 0; i < sizeof(air_continuation); ++i) {
        sc_airkiss_reply_to(air_continuation, i, settings.bssid);
    }
    // Wrong phone, EtherType, IPv4 layout, fragmentation, checksum,
    // destination and UDP ports or length must leave broadcast as the fallback.
    static const uint8_t wrong[] = {11, 13, 14, 17, 20, 21, 23, 24, 30, 35, 37, 39};
    for (unsigned i = 0; i < sizeof(wrong); ++i) {
        uint8_t frame[sizeof(air_continuation)];
        memcpy(frame, air_continuation, sizeof(frame));
        frame[wrong[i]] ^= 1;
        sc_airkiss_reply_to(frame, sizeof(frame), settings.bssid);
    }
    tick(80700, settings.bssid);
    assert(acks == 1);
    sc_airkiss_reply_to(air_continuation, sizeof(air_continuation), settings.bssid);
    direct = true;
    for (unsigned i = 1; i < 31; ++i) {
        tick(80700 + i * 100, settings.bssid);
    }
    direct = false;
    assert(acks == 30 && posts[SC_EVENT_SEND_ACK_DONE] == 1);
    assert(!sc_airkiss_pending() && restored == 1 && sc_stop() == ESP_OK);
    puts("PASS SmartConfig AirKiss guide dwell, event delivery, AP-specific ACK and stop");

    memset(posts, 0, sizeof(posts));
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    for (int i = 0; i <= 3; ++i) {
        tick(85000 + i * 120, NULL);
    }
    receive(air_open, sizeof(air_open) / sizeof(*air_open), 1, 0);
    tick(85361, NULL);
    assert(sc_airkiss_pending() && call(IDF_SC_ACK_STOP) == ESP_OK);
    assert(!sc_airkiss_pending() && restored == 2 && !acks);
    ack = (sc_ack_t){.type = settings.type, .token = settings.token};
    assert(call(IDF_SC_ACK_START, .input = &ack) == ESP_OK && resumed == 1);
    assert(sc_airkiss_pending() && sc_stop() == ESP_OK);
    assert(!sc_airkiss_pending() && restored == 3 && !acks);
    puts("PASS AirKiss reply address validation, broadcast fallback and cancellation");

    // An incomplete AirKiss enrollment must release its lock so ESPTouch
    // can win on the next channel, even within the same session.
    memset(posts, 0, sizeof(posts));
    assert(call(IDF_SC_TYPE, .value = SC_TYPE_ESPTOUCH_AIRKISS) == ESP_OK);
    cfg.esp_touch_v2_enable_crypt = true;
    cfg.esp_touch_v2_key = "example-test-key";
    assert(call(IDF_SC_START, .input = &cfg) == ESP_ERR_INVALID_ARG);
    cfg = (smartconfig_start_config_t)SMARTCONFIG_START_CONFIG_DEFAULT();
    assert(call(IDF_SC_START, .input = &cfg) == ESP_OK);
    for (int i = 0; i <= 3; ++i) {
        tick(90000 + i * 120, NULL);
    }
    receive(air_psk, 26, 1, 0);
    tick(90361, NULL);
    assert(posts[SC_EVENT_FOUND_CHANNEL] == 1 && !posts[SC_EVENT_GOT_SSID_PSWD]);
    assert(call(IDF_SC_TYPE, .value = SC_TYPE_AIRKISS) == ESP_FAIL);
    tick(100361, NULL);
    assert(idf.current == 6);
    receive(v1_open, sizeof(v1_open) / sizeof(*v1_open), 6, 0);
    tick(100362, NULL);
    assert(posts[SC_EVENT_FOUND_CHANNEL] == 2 && posts[SC_EVENT_SCAN_DONE] == 1);
    assert(posts[SC_EVENT_GOT_SSID_PSWD] == 1 && settings.type == SC_TYPE_ESPTOUCH);
    assert(settings.token == 16 && !settings.password[0]);
    assert(call(IDF_SC_RESERVED, .out = extra, .value = 3) == ESP_FAIL);
    assert(sc_stop() == ESP_OK && !monitor && !idf.scanning);
    puts("PASS SmartConfig combined mode unlocks on timeout and discards partial settings");
#endif
    adjacent_channel();
}
