// SPDX-License-Identifier: MIT
#include "dot11.h"
#include <assert.h>
#include <stdio.h>

static const uint8_t home[] = {2, 1, 2, 3, 4, 6};
static const uint8_t peer[] = {2, 1, 2, 3, 4, 1};
static const uint8_t local[] = {2, 0, 0, 1, 2, 3};
static unsigned visits, returns, probes, sleep_requests, wakes;
static bool failed_visit, failed_return, busy;
static uint8_t status, token;

static bool tune(uint8_t channel, bool visiting)
{
    if (visiting) {
        ++visits;
        assert(channel >= 1 && channel <= STA_MAX_CHANNEL);
        return !failed_visit;
    }
    ++returns;
    assert(channel == 6);
    return !failed_return;
}

static bool submit(const uint8_t *f, size_t len)
{
    if (f[0] == FC_ACTION) {
        assert(len >= HEADER + 4 + STA_FCS && same(f + RA, home));
        assert(f[HEADER] == 10 && (f[HEADER + 1] == 6 || f[HEADER + 1] == 8));
        token = f[HEADER + 2];
        status = f[HEADER + 3];
    } else if (f[0] == FC_NULL) {
        assert(len == HEADER + STA_FCS && same(f + RA, home) && (f[1] & TO_DS));
        if (f[1] & POWER_MGMT) {
            ++sleep_requests;
        } else {
            ++wakes;
        }
    } else {
        assert(f[0] == FC_PROBE_REQ && is_broadcast(f + RA));
        ++probes;
    }
    return !busy;
}

static void init(station_t *s)
{
    assert(sta_init(s, local, "lab", 6));
    assert(sta_tick(s, 0) == STA_TUNE);
    s->scan_mode = STA_SCAN_ACTIVE;
    s->scan_fallback = true;
    s->submit = submit;
    s->phase = STA_ASSOCIATED;
    s->deadline_ms = 10000;
    s->beacon_interval_tu = 100;
    s->mobility.tune = tune;
    s->mobility.enabled = true;
    memcpy(s->bssid, home, 6);
    visits = returns = probes = sleep_requests = wakes = 0;
    failed_visit = failed_return = busy = false;
}

static void sample(station_t *s, uint8_t id, int8_t rssi, int64_t now)
{
    uint8_t f[48 + STA_FCS] = {FC_BEACON};
    memset(f + RA, 255, 6);
    memcpy(f + TA, home, 6);
    memcpy(f + ADDR3, home, 6);
    f[TA + 5] = f[ADDR3 + 5] = id;
    f[32] = 100;
    f[34] = 1;
    memcpy(f + 36, (uint8_t[]){0,3,'l','a','b',1,2,0x82,12,3,1,s->roam.visiting}, 12);
    assert(sta_receive_hw(s, f, sizeof(f), now, 0, (rx_phy_t){.rssi = rssi}) == STA_IDLE);
    memset(f, 0, sizeof(f));
}

static void begin_visit(station_t *s, uint8_t ch, int64_t now)
{
    assert(sta_roam_step(s, now, false) == STA_IDLE && s->roam.phase == ROAM_HOME);
    assert(sta_roam_step(s, now, true) == STA_IDLE && sta_roam_null(s));
    assert(s->roam.phase == ROAM_BUFFERING && s->roam.visiting == ch);
    assert(sta_roam_step(s, now + 1, true) == STA_IDLE && sta_roam_null(s));
    sta_roam_ack(s, true, now + 2);
    assert(sta_roam_step(s, now + 3, true) == STA_IDLE && s->roam.phase == ROAM_LISTEN);
    assert(s->channel == 6 && same(s->bssid, home));
}

static void end_visit(station_t *s)
{
    int64_t end = s->roam.deadline_ms;
    assert(sta_roam_step(s, end, true) == STA_IDLE && s->roam.phase == ROAM_WAKING);
    sta_roam_ack(s, true, end + 1);
}

static void ranking(void)
{
    station_t s;
    init(&s);
    assert(!sta_roam_start(&s, NULL, 0, 1));
    for (unsigned i = 0; i < 3; ++i) {
        sta_roam_signal(&s, -80);
        assert(sta_roam_automatic(&s, 1) == (i == 2));
    }
    assert(sta_roam_start(&s, NULL, (1u << 1) | (1u << 11), 10));
    assert(!sta_roam_start(&s, peer, 0, 11));
    begin_visit(&s, 1, 12);
    sample(&s, 1, -73, 20);
    sample(&s, 6, -30, 21);
    assert(!s.candidates.count);
    sample(&s, 1, -72, 22);
    sample(&s, 2, -20, s.roam.deadline_ms);
    assert(s.candidates.count == 1 && s.candidates.list[0].rssi == -72);
    end_visit(&s);
    begin_visit(&s, 11, 200);
    sample(&s, 11, -50, 220);
    end_visit(&s);
    begin_visit(&s, 11, 400);
    sample(&s, 10, -40, 420); // The strongest AP vanished
    assert(!s.roam.offer);
    end_visit(&s);
    begin_visit(&s, 1, 600);
    sample(&s, 1, -70, 620);
    assert(s.roam.offer && sta_roam_step(&s, 621, false) == STA_IDLE);
    assert(sta_roam_step(&s, 622, true) == STA_FOUND && s.phase == STA_AUTHENTICATING);
    assert(s.channel == 1 && same(s.previous_ap, home) && same(s.bssid, peer));
    assert(s.reassociating && !s.roam.phase && !s.candidates.count);
    assert(visits == 4 && returns == 3 && probes == 4 && sleep_requests == 4 && wakes == 3);
    sta_deinit(&s);
    puts("PASS  Roaming RSSI trigger, hysteresis, channel visits, vanished AP and fresh fallback offer");
}

static void failure(void)
{
    station_t s;
    init(&s);
    assert(!sta_roam_start(&s, local, 0, 0) && !sta_roam_start(&s, home, 0, 0));
    assert(!sta_roam_start(&s, peer, 1u << 13, 0));
    s.mobility.pinned = true;
    assert(!sta_roam_start(&s, peer, 0, 0));
    s.mobility.pinned = false;
    assert(sta_roam_start(&s, peer, 1u << 1, 0));
    assert(sta_roam_step(&s, 0, true) == STA_IDLE && sta_roam_null(&s));
    sta_roam_ack(&s, false, 1);
    assert(!visits && sta_roam_step(&s, 2, true) == STA_IDLE && wakes == 1);
    sta_roam_ack(&s, true, 3);
    assert(!s.roam.phase && s.phase == STA_ASSOCIATED && same(s.bssid, home));
    failed_visit = true;
    assert(sta_roam_start(&s, peer, 1u << 1, 10));
    assert(sta_roam_step(&s, 10, true) == STA_IDLE && sta_roam_null(&s));
    sta_roam_ack(&s, true, 11);
    assert(sta_roam_step(&s, 12, true) == STA_IDLE && wakes == 2);
    sta_roam_ack(&s, true, 13);
    assert(!s.roam.phase && s.phase == STA_ASSOCIATED);
    failed_visit = false;
    failed_return = true;
    assert(sta_roam_start(&s, peer, 1u << 1, 20));
    begin_visit(&s, 1, 21);
    assert(sta_roam_step(&s, 400, true) == STA_DISCONNECTED);
    assert(!s.roam.phase && !s.channel);
    sta_deinit(&s);
    puts("PASS  Roaming refuses a pinned BSSID, handles lost PM ACKs and recovers from retune errors");
}

static void single_channel(void)
{
    station_t s;
    init(&s);
    s.scan_fallback = false;
    s.mobility.floor = -60;
    assert(sta_roam_start(&s, peer, 0, 100));
    assert(sta_roam_step(&s, 100, true) == STA_IDLE && s.roam.visiting == 6);
    sample(&s, 1, -61, 110);
    sample(&s, 7, -30, 120);
    assert(!s.roam.offer);
    assert(sta_roam_step(&s, 410, true) == STA_IDLE && !s.roam.phase);
    for (unsigned i = 0; i < 3; ++i) {
        sta_roam_signal(&s, -90);
    }
    assert(!sta_roam_automatic(&s, 30099) && sta_roam_automatic(&s, 30100));
    assert(visits == 1 && wakes == 0 && returns == 1);
    assert(sta_roam_start(&s, peer, 0, 1100));
    assert(sta_roam_step(&s, 1100, true) == STA_IDLE);
    sample(&s, 1, -50, 1110);
    assert(s.roam.offer);
    s.csa.target = 1;
    assert(sta_roam_step(&s, 1120, true) == STA_IDLE && !s.roam.phase);
    assert(s.phase == STA_ASSOCIATED && same(s.bssid, home));
    s.csa.target = 0;
    assert(sta_roam_start(&s, peer, 0, 1200));
    assert(sta_roam_step(&s, 1200, true) == STA_IDLE);
    sample(&s, 1, -50, 1210);
    assert(sta_roam_step(&s, 1500, true) == STA_IDLE && !s.roam.offer);
    assert(s.phase == STA_ASSOCIATED && same(s.bssid, home)); // DMA held up the commit
    assert(sta_roam_start(&s, peer, 0, 1600));
    assert(sta_roam_step(&s, 1600, true) == STA_IDLE);
    sample(&s, 1, -50, 1610);
    sta_deinit(&s);
    puts("PASS  Directed roaming respects RSSI floor, current channel, cooldown, CSA and shutdown");
}

static void reports(void)
{
    uint8_t ie[] = {52, 16, 2, 9, 2, 4, 6, 1, 0, 1, 2, 0x80, 81, 11, 7, 3, 1, 190,
                    3, 1, 200};
    neighbor_list_t list;
    assert(neighbors_read(&list, NULL, 0) && !list.count);
    for (size_t n = 1; n < 18; ++n) {
        assert(!neighbors_read(&list, ie, n));
    }
    assert(neighbors_read(&list, ie, 18) && list.count == 1);
    uint8_t encoded[NEIGHBOR_MAX_LEN];
    assert(neighbors_write(&list, encoded) == 18 && !memcmp(encoded, ie, 18));
    assert(list.entries[0].bssid_info == 0x80020100u && list.entries[0].preference == 190);
    ie[1] = 12;
    assert(!neighbors_read(&list, ie, 14));
    ie[1] = 19;
    assert(!neighbors_read(&list, ie, sizeof(ie))); // Duplicate preference
    ie[18] = 4;
    assert(neighbors_read(&list, ie, sizeof(ie)));
    ie[19] = 2;
    assert(!neighbors_read(&list, ie, sizeof(ie)));
    ie[1] = 16;
    ie[12] = 115;
    assert(neighbors_read(&list, ie, 18) && !list.count);
    ie[12] = 83;
    assert(neighbors_read(&list, ie, 18) && !list.count);
    ie[12] = 81;
    ie[2] = 1;
    assert(neighbors_read(&list, ie, 18) && !list.count);
    ie[2] = 2;
    uint8_t many[18 * (CEDARMAC_MAX_NEIGHBORS + 2) + 1];
    for (size_t i = 0; i < sizeof(many) / 18; ++i) {
        ie[7] = i ? i : 1; // Duplicate first BSSID.
        memcpy(many + 18 * i, ie, 18);
    }
    many[sizeof(many) - 1] = 52;
    assert(neighbors_read(&list, many, sizeof(many) - 1));
    assert(list.count == CEDARMAC_MAX_NEIGHBORS && list.entries[1].bssid[5] == 2);
    assert(!neighbors_read(&list, many, sizeof(many)));
    puts("PASS  Neighbor IE lengths, subelements, operating classes, duplicates and bounded lists");
}

static void hints(void)
{
    station_t s;
    init(&s);
    s.rrm.channels = (1u << 11) | (1u << 13);
    s.rrm.refresh_ms = 500;
    sta_roam_signal(&s, -80);
    uint16_t mask = (1u << 1) | (1u << 11);
    assert(sta_roam_start(&s, NULL, mask, 1));
    begin_visit(&s, 11, 1);
    end_visit(&s);
    begin_visit(&s, 1, 200);
    end_visit(&s);
    assert(!s.roam.phase && sta_roam_start(&s, NULL, mask, 500));
    begin_visit(&s, 1, 500);
    sta_deinit(&s);
    puts("PASS  Fresh neighbor hints reorder permitted visits with full fallback and expiry");
}

#ifdef CONFIG_CEDARMAC_MBO
static void mbo_transitions(void)
{
    station_t s;
    init(&s);
    mbo_config_t cfg = {0};
    s.mbo = (sta_mbo_t){.config = &cfg, .capable = true};
    s.btm.enabled = s.btm.supported = true;
    uint8_t body[] = {10, 7, 5, 7, 0, 0, 25,
                      52, 16, 2, 1, 2, 3, 4, 11, 0, 0, 0, 0, 81, 11, 7, 3, 1, 70,
                      52, 16, 2, 1, 2, 3, 4, 1, 0, 0, 0, 0, 81, 1, 7, 3, 1, 90,
                      221, 11, 0x50, 0x6f, 0x9a, 22, 6, 1, 4, 8, 2, 6, 0};
    assert(mbo_add(&cfg.channels, 81, 1, 1, 1));
    assert(mbo_add(&cfg.channels, 81, 11, 255, 0));
    sta_btm_request(&s, body, sizeof(body), 10);
    assert(cfg.blocked_until_ms == 6010 && same(cfg.blocked_bssid, home));
    sta_btm_step(&s, 11, true, true);
    begin_visit(&s, 11, 11);
    sta_deinit(&s);
    init(&s);
    cfg = (mbo_config_t){0};
    s.mbo = (sta_mbo_t){.config = &cfg, .capable = true};
    s.btm.enabled = s.btm.supported = true;
    assert(mbo_add(&cfg.channels, 81, 1, 0, 3));
    assert(mbo_add(&cfg.channels, 81, 11, 0, 1));
    body[3] = 3; // Retry delay has no force without imminent disassociation.
    sta_btm_request(&s, body, sizeof(body), 20);
    sta_btm_step(&s, 21, true, true);
    assert(!cfg.blocked_until_ms && !s.roam.phase && status == BTM_NO_TARGET);
    sta_deinit(&s);
    puts("PASS  MBO channel priorities, candidate exclusion and imminent-only retry delay");
}
#endif

static void requests(void)
{
    station_t s;
    init(&s);
    uint8_t body[] = {10, 7, 5, 3, 0, 0, 25,
                      52, 16, 2, 1, 2, 3, 4, 11, 0, 0, 0, 0, 81, 11, 7, 3, 1, 70,
                      52, 16, 2, 1, 2, 3, 4, 1, 0, 0, 0, 0, 81, 1, 7, 3, 1, 90};
    sta_btm_request(&s, body, sizeof(body), 0);
    assert(!s.btm.phase);
    s.btm.enabled = s.btm.supported = true;
    assert(sta_btm_query(&s, 1, NULL, 0));
    sta_btm_step(&s, 10, true, true);
    assert(s.btm.phase == BTM_WAIT && !sta_roam_start(&s, peer, 0, 11));
    sta_btm_step(&s, 1010, true, true);
    assert(!s.btm.phase);
    for (size_t n = 0; n < sizeof(body); ++n) {
        if (n != 7 && n != 25) {
            sta_btm_request(&s, body, n, 1010);
            assert(!s.btm.phase);
        }
    }
    body[3] |= BTM_TERMINATION;
    sta_btm_request(&s, body, sizeof(body), 1011);
    assert(!s.btm.phase);
    body[3] = BTM_ESS_LEAVE;
    sta_btm_request(&s, body, sizeof(body), 1012);
    assert(!s.btm.phase);
    body[3] = 3;
    s.mobility.pinned = true;
    sta_btm_request(&s, body, sizeof(body), 1020);
    sta_btm_step(&s, 1020, true, true);
    assert(s.btm.phase == BTM_ACK && status == BTM_DECLINE && token == 5 && !visits);
    sta_btm_ack(&s, true);
    s.mobility.pinned = false;
    body[6] = 1;
    sta_btm_request(&s, body, sizeof(body), 1030);
    sta_btm_step(&s, 1133, true, true);
    assert(status == BTM_NO_TARGET && !visits);
    sta_btm_ack(&s, true);
    body[6] = 25;
    body[24] = body[42] = 0;
    sta_btm_request(&s, body, sizeof(body), 1200);
    sta_btm_step(&s, 1200, true, true);
    assert(status == BTM_NO_TARGET && !visits && !s.roam.phase);
    sta_btm_ack(&s, true);
    body[24] = 70;
    body[42] = 90;
    sta_btm_request(&s, body, sizeof(body), 1300);
    sta_btm_step(&s, 1300, true, true);
    begin_visit(&s, 1, 1300);
    end_visit(&s);
    sta_btm_step(&s, 1700, true, true);
    begin_visit(&s, 11, 1700);
    sample(&s, 11, -60, 1710);
    assert(sta_roam_step(&s, 1711, true) == STA_IDLE && s.btm.selected.offer);
    sta_roam_ack(&s, true, 1712);
    sta_btm_step(&s, 1712, true, true);
    assert(status == BTM_ACCEPT && s.btm.phase == BTM_ACK);
    sta_btm_ack(&s, false);
    assert(!s.btm.phase && !s.btm.selected.offer && s.phase == STA_ASSOCIATED && same(s.bssid, home));
    puts("PASS  BTM lengths, expiry, pinning, preference, zero exclusion, fallback and lost response ACK");

    sta_btm_request(&s, body, sizeof(body), 1800);
    sta_btm_step(&s, 1800, true, true);
    begin_visit(&s, 1, 1800);
    sample(&s, 1, -57, 1810);
    sta_roam_step(&s, 1810, true);
    sta_roam_ack(&s, true, 1811);
    sta_btm_step(&s, 1811, true, false);
    assert(s.btm.phase == BTM_REPLY);
    sta_btm_step(&s, 2110, true, true);
    assert(status == BTM_NO_TARGET && s.phase == STA_ASSOCIATED);
    sta_btm_ack(&s, true);
    sta_btm_request(&s, body, sizeof(body), 2200);
    sta_btm_step(&s, 2200, true, true);
    begin_visit(&s, 1, 2200);
    sample(&s, 1, -55, 2210);
    sta_roam_step(&s, 2210, true);
    assert(s.btm.selected.offer);
    sta_deinit(&s);
    puts("PASS  BTM cancels stale acceptance and releases checked frames on shutdown");
}

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
static cedarmac_measurement_t result;

static bool report(const uint8_t *f, size_t len)
{
    assert(f[0] == FC_ACTION && same(f + RA, home));
    assert(len > HEADER + STA_FCS);
    return !busy && measurement_result(&result, f + HEADER, len - HEADER - STA_FCS, home, 6);
}

static void request(station_t *s, cedarmac_measure_type_t kind, int64_t now)
{
    uint8_t body[RM_REQUEST_MAX];
    result = (cedarmac_measurement_t){.type = kind, .token = 1};
    measurement_request_t req = {.type = kind, .token = 1, .dialog = 1, .duration_tu = 100};
    size_t n = measurement_request(body, &req, home, 6, 16);
    sta_rrm_response(s, body, n, now, -52);
    assert(rrm_busy(&s->rrm));
    assert(!sta_rrm_request(s, now, false));
}

static void measurements(void)
{
    station_t s;
    init(&s);
    s.submit = report;
    s.rrm.enabled = s.rrm.capable = s.rrm.supported = true;
    request(&s, CEDARMAC_MEASURE_TABLE, 0);
    sta_rrm_step(&s, 0, true);
    assert(result.status == CEDARMAC_MEASURE_EMPTY);
    sta_rrm_beacon(&s, 75000, -42, 75);
    request(&s, CEDARMAC_MEASURE_TABLE, 100);
    sta_rrm_step(&s, 100, true);
    assert(result.status == CEDARMAC_MEASURE_READY && result.rcpi == 136);
    assert(!result.duration_tu && !result.start_tsf && result.parent_tsf == 75000);
    request(&s, CEDARMAC_MEASURE_TABLE, 405);
    sta_rrm_step(&s, 405, true);
    assert(result.status == CEDARMAC_MEASURE_EMPTY);
    s.channel = 11;
    sta_rrm_beacon(&s, 405000, -33, 405);
    s.channel = 6;
    request(&s, CEDARMAC_MEASURE_TABLE, 406);
    sta_rrm_step(&s, 406, true);
    assert(result.status == CEDARMAC_MEASURE_EMPTY);

    request(&s, CEDARMAC_MEASURE_PASSIVE, 500);
    sta_rrm_beacon(&s, 510000, -56, 510);
    sta_rrm_step(&s, 602, true);
    assert(result.status == CEDARMAC_MEASURE_PENDING);
    busy = true;
    sta_rrm_step(&s, 603, true);
    sta_rrm_beacon(&s, 620000, -23, 620);
    assert(rrm_busy(&s.rrm) && result.status == CEDARMAC_MEASURE_PENDING);
    busy = false;
    sta_rrm_step(&s, 621, true);
    assert(!rrm_busy(&s.rrm) && result.status == CEDARMAC_MEASURE_READY);
    assert(result.duration_tu == 100 && result.start_tsf == 500000);
    assert(result.parent_tsf == 510000 && result.rcpi == 108);
    request(&s, CEDARMAC_MEASURE_PASSIVE, 700);
    sta_rrm_beacon(&s, 803000, -23, 803);
    sta_rrm_step(&s, 803, true);
    assert(result.status == CEDARMAC_MEASURE_EMPTY);
    request(&s, CEDARMAC_MEASURE_PASSIVE, 810);
    sta_rrm_beacon(&s, 40, -55, 830);
    sta_rrm_step(&s, 915, true);
    assert(result.status == CEDARMAC_MEASURE_READY && !result.start_tsf);
    request(&s, CEDARMAC_MEASURE_PASSIVE, 950);
    s.csa.target = 11;
    sta_rrm_step(&s, 951, true);
    assert(!rrm_busy(&s.rrm) && result.status == CEDARMAC_MEASURE_PENDING);
    sta_rrm_reset(&s);
    assert(s.rrm.enabled && !s.rrm.channel && !s.rrm.capable && !s.rrm.supported);
    sta_deinit(&s);
    puts("PASS  Serving beacon cache, passive measurement bounds, busy TX and channel change");
}
#endif

int main(void)
{
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    measurements();
#endif
    ranking();
    failure();
    single_channel();
    reports();
    hints();
#ifdef CONFIG_CEDARMAC_MBO
    mbo_transitions();
#endif
    requests();
}
