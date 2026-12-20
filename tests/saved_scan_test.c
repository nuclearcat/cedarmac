// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "station.h"

static const uint8_t local[6] = {2,1,2,3,4,5};
static const uint8_t pmk[32] = {1};
static const sta_network_t profiles[] = {
    {"alpha", 6, PERSONAL_WPA2, pmk},
    {"bravo", 0, PERSONAL_WPA2, pmk},
    {"charlie", 1, PERSONAL_WPA, pmk},
    {"delta", 13, PERSONAL_WPA2, pmk},
};
static unsigned probes;
static bool busy;
static char name[33];

static bool submit(const uint8_t *frame, size_t length)
{
    assert(length > 26 && frame[0] == 0x40 && frame[24] == 0 && frame[25] <= 32);
    if (busy) {
        return false;
    }
    memcpy(name, frame + 26, frame[25]);
    name[frame[25]] = 0;
    ++probes;
    return true;
}

static void start(station_t *s, bool fallback)
{
    probes = 0;
    assert(sta_init(s, local, profiles[0].ssid, 6));
    s->scan_mode = STA_SCAN_DIRECTED;
    s->strongest = true;
    s->submit = submit;
    sta_set_scan_sleep(s, true);
    assert(sta_saved(s, profiles, 4, fallback, false));
}

static sta_event_t offer(station_t *s, unsigned i, int id, int signal, bool probe, int64_t now)
{
    uint8_t frame[128] = {[32] = 100, [34] = 0x11};
    frame[0] = probe ? 0x50 : 0x80;
    if (probe) {
        memcpy(frame + 4, local, 6);
    } else {
        memset(frame + 4, 255, 6);
    }
    frame[10] = frame[16] = 2;
    frame[15] = frame[21] = id;
    size_t n = strlen(profiles[i].ssid);
    frame[37] = n;
    memcpy(frame + 38, profiles[i].ssid, n);
    const uint8_t tags[] = {
        1,2,0x82,12, 3,1,s->channel,
        48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0,
    };
    memcpy(frame + 38 + n, tags, sizeof(tags));
    return sta_receive_hw(s, frame, 38 + n + sizeof(tags) + STA_FCS, now, 0,
                          (rx_phy_t){.rssi = signal});
}

static void shared_pass(void)
{
    station_t s;
    start(&s, true);
    unsigned seen = 0;
    for (unsigned i = 0; i < 12; ++i) {
        int64_t now = s.deadline_ms;
        assert(sta_tick(&s, now) == STA_TUNE && !s.networks.index);
        assert(!(seen & (1u << s.channel)));
        seen |= 1u << s.channel;
        if (s.channel == 13) {
            assert(!sta_probe(&s, now) && s.deadline_ms == now + STA_PASSIVE_DWELL_MS);
            continue;
        }
        assert(sta_probe(&s, now) && !strcmp(name, "alpha"));
        if (s.channel == 6) {
            assert(offer(&s, 1, 1, -10, true, now + 1) == STA_IDLE);
            assert(!s.networks.batch.reserve[1].count);
        }
        busy = true;
        assert(sta_tick(&s, now + 1) == STA_IDLE);
        busy = false;
        for (unsigned j = 1; j < 4; ++j) {
            assert(sta_tick(&s, now + j + 1) == STA_IDLE && !strcmp(name, profiles[j].ssid));
        }
        assert(!sta_probe(&s, now + 5) && s.deadline_ms == now + STA_ACTIVE_DWELL_MS);
        if (s.channel == 6) {
            assert(offer(&s, 1, 2, -82, true, now + 6) == STA_IDLE);
            assert(offer(&s, 1, 3, -55, true, now + 7) == STA_IDLE);
            assert(offer(&s, 2, 4, -10, true, now + 8) == STA_IDLE);
            assert(!s.networks.batch.reserve[2].count); // WPA-only profile, RSN-only AP
            assert(offer(&s, 3, 5, -30, true, now + 9) == STA_IDLE);
            assert(offer(&s, 0, 6, -20, true, s.deadline_ms) == STA_IDLE);
        }
    }
    assert(seen == (STA_DEFAULT_CHANNELS | 1u << 13) && probes == 44);
    int64_t now = s.deadline_ms;
    assert(sta_tick(&s, now) == STA_TUNE && s.networks.index == 1 && s.channel == 6);
    assert(s.candidates.confirming && s.candidates.list[0].bssid[5] == 3);
    assert(sta_probe(&s, now) && !strcmp(name, "bravo") && !sta_probe(&s, now + 1));
    assert(offer(&s, 1, 2, -45, true, now + 1) == STA_IDLE);
    assert(offer(&s, 1, 3, -55, true, now + 2) == STA_FOUND && s.joined_by_probe);
    sta_deinit(&s);
    puts("PASS  Four saved SSIDs share one pass with priority, security, fresh confirmation and busy retries");
}

static void channel_policy(void)
{
    station_t s;
    start(&s, false);
    assert(sta_tick(&s, 0) == STA_TUNE && s.channel == 6);
    assert(sta_probe(&s, 0) && !strcmp(name, "alpha"));
    assert(sta_tick(&s, 1) == STA_IDLE && !strcmp(name, "bravo") && !sta_probe(&s, 2));
    assert(offer(&s, 3, 7, -20, false, 3) == STA_IDLE && !s.networks.batch.reserve[3].count);
    assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == 7);
    assert(sta_probe(&s, s.deadline_ms - 350) && !strcmp(name, "bravo"));
    assert(offer(&s, 0, 8, -15, false, s.deadline_ms - 10) == STA_IDLE && !s.candidates.count);
    sta_deinit(&s);

    start(&s, true);
    assert(sta_share_channel(&s, 1));
    s.scan_mode = STA_SCAN_ACTIVE;
    assert(sta_tick(&s, 0) == STA_TUNE && sta_probe(&s, 0) && !name[0]);
    assert(!sta_probe(&s, 1) && probes == 1 && s.channel == 1);
    assert(sta_tick(&s, 350) == STA_TUNE && s.channel == 1 && !s.networks.tried);
    sta_deinit(&s);

    start(&s, true);
    s.scan_mode = STA_SCAN_PASSIVE;
    for (unsigned i = 0; i < 12; ++i) {
        assert(sta_tick(&s, s.deadline_ms) == STA_TUNE);
    }
    assert(sta_tick(&s, 4200) == STA_IDLE && s.phase == STA_SCAN_WAIT);
    assert(!probes && s.deadline_ms == 5200 && !s.networks.tried);
    assert(sta_tick(&s, 5200) == STA_TUNE && s.channel == 6);
    sta_deinit(&s);
    puts("PASS  Saved channel filters, APSTA lock, one wildcard and one sleep backoff per shared pass");
}

static void shared_timing(void)
{
    sta_network_t automatic[4];
    memcpy(automatic, profiles, sizeof(automatic));
    for (unsigned i = 0; i < 4; ++i) {
        automatic[i].channel = 0;
    }
    station_t s;
    probes = 0;
    assert(sta_init(&s, local, profiles[0].ssid, 0));
    s.submit = submit;
    s.scan_mode = STA_SCAN_DIRECTED;
    sta_set_scan_sleep(&s, true);
    assert(sta_saved(&s, automatic, 4, false, false));
    s.next_channel = 13; // Previous AP moved outside the next pass.
    for (unsigned i = 0; i < STA_SCAN_CHANNELS; ++i) {
        int64_t now = i * STA_ACTIVE_DWELL_MS;
        assert(sta_tick(&s, now) == STA_TUNE && s.channel == i + 1);
        assert(sta_probe(&s, now));
        for (unsigned j = 1; j < 4; ++j) {
            assert(sta_tick(&s, now + j) == STA_IDLE);
        }
        assert(s.deadline_ms == now + STA_ACTIVE_DWELL_MS);
    }
    assert(probes == 44 && s.deadline_ms == 1320);
    assert(sta_tick(&s, 1320) == STA_IDLE && s.phase == STA_SCAN_WAIT);
    assert(sta_tick(&s, s.deadline_ms) == STA_TUNE);
    int64_t end = s.deadline_ms;
    busy = true;
    assert(!sta_probe(&s, end - 300));
    busy = false;
    assert(sta_tick(&s, end - 5) == STA_IDLE && s.deadline_ms == end);
    assert(sta_tick(&s, end) == STA_TUNE && s.channel == 2);
    sta_deinit(&s);
    puts("PASS  Four absent networks take 11 active dwells, including recovery after a channel change");
}

static void fallback_confirmation(void)
{
    station_t s;
    start(&s, true);
    s.strongest = false;
    assert(sta_share_channel(&s, 6));
    assert(sta_tick(&s, 0) == STA_TUNE && sta_probe(&s, 0));
    assert(offer(&s, 1, 7, -80, false, 1) == STA_IDLE);
    assert(offer(&s, 1, 8, -35, false, 2) == STA_IDLE);
    assert(sta_tick(&s, 350) == STA_TUNE && s.networks.index == 1);
    assert(s.candidates.confirming && s.candidates.list[0].bssid[5] == 7);
    assert(offer(&s, 1, 7, -80, false, 700) == STA_IDLE);
    assert(sta_tick(&s, 700) == STA_TUNE && s.candidates.list[0].bssid[5] == 8);
    assert(offer(&s, 1, 8, -35, false, 701) == STA_FOUND);
    sta_deinit(&s);
    puts("PASS  First-match fallback keeps discovery order and skips late confirmations");
}

int main(void)
{
    shared_pass();
    channel_policy();
    shared_timing();
    fallback_confirmation();
}
