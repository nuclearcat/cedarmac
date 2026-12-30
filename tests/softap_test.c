// SPDX-License-Identifier: MIT
// Connect an actual CedarMAC station to the AP without a radio.
#include "softap.h"
#include "ap_auth.h"
#include "dot11.h"
#include "rx_dma.h"
#include "ie.h"
#include "wmm.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include "utils/os.h"

static const uint8_t phone[] = {2, 1, 2, 3, 4, 5};
static uint8_t uplink[STA_MAX_TX], downlink[STA_MAX_TX];
static size_t up;
static softap_tx_t meta;
static sta_ethernet_t delivered;
static unsigned online, left;
static sta_tim_t tim;

// Observe actual programming as well as admission events. The station in
// this test uses software crypto. Only the AP writes the register bank.
wmac_t test_mac;
static unsigned auth_starts, pairwise_programs, group_programs;
static struct {
    struct integrity_key *recipient[2];
    int slot[2];
    unsigned count;
} integrity;

bool __real_bip_install(struct integrity_key *, int, const uint8_t *, size_t, const uint8_t *, size_t);
bool __wrap_bip_install(struct integrity_key *slots, int id, const uint8_t *key, size_t len,
                        const uint8_t *sequence, size_t size)
{
    bool installed = __real_bip_install(slots, id, key, len, sequence, size);
    if (installed) {
        unsigned i = integrity.count++ % 2;
        integrity.recipient[i] = slots;
        integrity.slot[i] = id;
    }
    return installed;
}

bool __real_wmac_set_ap_key(wmac_t *, unsigned, unsigned, const uint8_t *, const uint8_t *);
bool __wrap_wmac_set_ap_key(wmac_t *mac, unsigned iface, unsigned slot,
                            const uint8_t *peer, const uint8_t *key)
{
    assert(mac == &test_mac);
    if (slot >= WMAC_PAIRWISE_SLOT) {
        ++pairwise_programs;
    } else {
        ++group_programs;
    }
    return __real_wmac_set_ap_key(mac, iface, slot, peer, key);
}

bool __real_ap_auth_start(ap_auth_t *ap, unsigned aid);
bool __wrap_ap_auth_start(ap_auth_t *ap, unsigned aid)
{
    ++auth_starts;
    return __real_ap_auth_start(ap, aid);
}

static unsigned softap_receive(softap_t *ap, const uint8_t *f, size_t len, size_t stripped, int64_t now)
{
    return softap_receive_phy(ap, f, len, stripped, (rx_phy_t){0}, now);
}

static void delivery(sta_ethernet_t packet)
{
    assert(!delivered.bytes);
    delivered = packet;
}

static void check_packet(const uint8_t *data, size_t len)
{
    assert(delivered.len == len && !memcmp(data, delivered.bytes, len));
    free(delivered.bytes);
    delivered = (sta_ethernet_t){0};
}

static void event(softap_event_t kind, unsigned aid)
{
    assert(aid && aid <= SOFTAP_MAX_CLIENTS);
    online += kind == AP_ONLINE;
    left += kind == AP_LEFT;
}

static bool send(const uint8_t *f, size_t n)
{
    assert(!up && n <= sizeof(uplink));
    memcpy(uplink, f, n);
    up = n;
    return true;
}

static void beacon(sta_tim_t info)
{
    tim = info;
}

static const softap_config_t lab = {
    .mac = {2, 3, 5, 7, 11, 13}, .ssid = "cedar-test", .channel = 6,
    .max_clients = 4, .deliver = delivery, .event = event,
};

static size_t next(softap_t *ap, int64_t now)
{
    return softap_next_tx(ap, now, downlink, &meta);
}

static unsigned matched;

static void probe_event(const uint8_t mac[6])
{
    assert(same(mac, phone));
    ++matched;
}

static void discovery(void)
{
    softap_config_t cfg = lab;
    assert(!softap_create(NULL));
    cfg.channel = 12;
    assert(!softap_create(&cfg));
    cfg.channel = 1;
    cfg.max_clients = SOFTAP_MAX_CLIENTS + 1;
    assert(!softap_create(&cfg));
    cfg = lab;
    cfg.hidden = true;
    cfg.on_probe = probe_event;
    softap_t *ap = softap_create(&cfg);
    station_t s;
    assert(ap && sta_init(&s, phone, lab.ssid, 6));
    assert(sta_tick(&s, 0) == STA_TUNE);
    s.submit = send;
    s.scan_mode = STA_SCAN_ACTIVE;
    size_t n = next(ap, 0);
    assert(n && downlink[0] == FC_BEACON && !downlink[37]);
    assert(sta_receive(&s, downlink, n, 1) == STA_IDLE);
    assert(sta_probe(&s, 1));
    softap_receive(ap, uplink, up, 0, 1000);
    up = 0;
    assert(!next(ap, 2000)); // Hidden AP ignores wildcard probes.
    assert(sta_tick(&s, 350) == STA_TUNE);
    s.scan_mode = STA_SCAN_DIRECTED;
    assert(sta_probe(&s, 350));
    n = next(ap, 350000);
    assert(n && downlink[0] == FC_BEACON && !next(ap, 350000)); // no catch-up burst
    uplink[26] ^= 1;
    softap_receive(ap, uplink, up, 0, 350000);
    assert(!next(ap, 350000));
    uplink[26] ^= 1;
    softap_receive(ap, uplink, up, 0, 351000);
    assert(matched == 1);
    up = 0;
    n = next(ap, 352000);
    assert(n && downlink[0] == FC_PROBE_RESP && same(downlink + RA, phone));
    assert(sta_receive(&s, downlink, n, 352) == STA_FOUND && s.joined_by_probe);
    softap_destroy(ap);
    puts("PASS  SoftAP channel limits, hidden beacons, directed discovery and catch-up scheduling");
}

static void check_country(size_t n, const uint8_t *body)
{
    assert(n >= HEADER + 12 + STA_FCS);
    ie_reader_t tags = {downlink + HEADER + 12, n - HEADER - 12 - STA_FCS};
    unsigned count = 0;
    const uint8_t *p;
    while ((p = ie_next(&tags))) {
        if (p[0] == 7) {
            assert(body && p[1] == 6 && !memcmp(p + 2, body, 6));
            ++count;
        }
    }
    assert(!tags.left && count == (body != NULL));
}

static void country(void)
{
    softap_config_t cfg = lab;
    cfg.channels = (1u << 12) | (1u << 13);
    assert(!softap_create(&cfg));
    cfg.channel = 13;
    softap_t *ap = softap_create(&cfg);
    assert(ap);
    check_country(next(ap, 0), NULL);
    const uint8_t body[] = {'D', 'E', 'I', 12, 2, 20};
    softap_set_country(ap, cfg.channels, body);
    check_country(next(ap, SOFTAP_BEACON_US), body);
    assert(!softap_switch_due(ap, 6, 1, SOFTAP_BEACON_US));
    station_t s;
    assert(sta_init(&s, phone, lab.ssid, 13));
    s.channels = s.probe_channels = cfg.channels;
    s.scan_mode = STA_SCAN_ACTIVE;
    s.scan_fallback = true;
    s.submit = send;
    assert(sta_tick(&s, 0) == STA_TUNE && s.channel == 13 && s.next_channel == 12);
    assert(!sta_channel_allowed(&s, 1) && sta_channel_allowed(&s, 12));
    assert(sta_probe(&s, 1));
    softap_receive(ap, uplink, up, 0, SOFTAP_BEACON_US + 1);
    up = 0;
    size_t n = next(ap, SOFTAP_BEACON_US + 2);
    assert(n && downlink[0] == FC_PROBE_RESP);
    check_country(n, body);
    s.probe_channels = 0;
    assert(sta_tick(&s, 400) == STA_TUNE && s.channel == 12 && s.next_channel == 13);
    assert(!sta_probe(&s, 401) && sta_pass_complete(&s, 800));
    softap_set_country(ap, cfg.channels, NULL);
    check_country(next(ap, 2 * SOFTAP_BEACON_US), NULL);
    softap_destroy(ap);
    puts("PASS  Restricted join cycle and Country IE in SoftAP beacons and probe responses");
}

static bool parameters(size_t len, size_t start, bool uapsd)
{
    const uint8_t expected[] = {
        221, 24, 0, 0x50, 0xf2, 2, 1, 1, uapsd ? WMM_AP_UAPSD : 0, 0,
        3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0,
    };
    assert(len >= start + STA_FCS);
    ie_reader_t r = {downlink + start, len - start - STA_FCS};
    const uint8_t *ie;
    bool found = false;
    while ((ie = ie_next(&r))) {
        if (ie[0] == 221 && ie[1] >= 4 && !memcmp(ie + 2, expected + 2, 4)) {
            assert(!found && ie[1] == 24 && !memcmp(ie, expected, sizeof(expected)));
            found = true;
        }
    }
    assert(!r.left);
    return found;
}

typedef enum { LEGACY_PEER, WMM_PEER, HT_PEER, HT_LONG_GI } peer_mode_t;
enum {
    USE_RRM = 1, USE_BTM = 2, USE_FT = 4, REQUIRE_PMF = 8, DISABLE_PMF = 16,
    USE_SCAN = 32, USE_OWE = 64, FORCE_HT20 = 128, INTOLERANT = 256,
    AP_UAPSD = 512, UAPSD_SHIFT = 10, USE_WDS = 1u << 16,
};

#ifdef CONFIG_CEDARMAC_AP_WDS
static uint8_t wired[STA_MAX_ETHERNET];
static size_t wired_len;

static void deliver_wired(void *arg, const uint8_t *frame, size_t len)
{
    assert(arg == wired && !wired_len && len <= sizeof(wired));
    memcpy(wired, frame, len);
    wired_len = len;
}

static const cedarmac_wds_config_t bridge = {
    .clients = {{0x3e, 2, 3, 4, 5, 1}, {0x3e, 2, 3, 4, 5, 2}},
    .count = 2, .receive = deliver_wired, .arg = wired,
};
#endif

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
static int8_t test_power(void)
{
    return 62; // 15.5 dBm
}
#endif

#ifdef CONFIG_CEDARMAC_MBO
static mbo_config_t *mbo_profile;
#endif

static void join_named(softap_t *ap, station_t *s, const uint8_t *addr, int64_t now,
                       const uint8_t *pmk, peer_mode_t mode, uint8_t basic, unsigned options,
                       const char *ssid)
{
    assert(sta_init(s, addr, ssid, lab.channel));
#ifdef CONFIG_CEDARMAC_AP_WDS
    s->wds = options & USE_WDS ? &bridge : NULL;
#endif
    s->rrm.enabled = options & USE_RRM;
#ifdef CONFIG_CEDARMAC_MBO
    s->mbo.config = mbo_profile;
#endif
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    s->rrm.power_quarter_dbm = test_power;
#endif
    s->btm.enabled = options & USE_BTM;
    s->ft_enabled = options & USE_FT;
    s->disable_11b = basic == TX_OFDM_6;
    s->ht_enabled = mode == HT_PEER || mode == HT_LONG_GI;
    s->allow_sgi = mode == HT_PEER;
    s->allow_ht40 = !(options & FORCE_HT20);
    s->uapsd = (options >> UAPSD_SHIFT) & WMM_UAPSD_ALL;
    s->submit = send;
    s->deliver = delivery;
    s->on_beacon = beacon;
    s->scan_mode = options & USE_SCAN ? STA_SCAN_DIRECTED : STA_SCAN_ACTIVE;
    if (options & USE_OWE) {
        assert(!pmk && sta_secure(s, PERSONAL_OWE, NULL, send));
    } else if (pmk) {
        assert(sta_secure(s, PERSONAL_WPA2, pmk, send));
        if (options & (REQUIRE_PMF | DISABLE_PMF)) {
            assert(personal_set_pmf(s->security, options & REQUIRE_PMF ?
                                    CEDAR_PMF_REQUIRED : CEDAR_PMF_OFF));
        }
    }
    assert(sta_tick(s, now / 1000) == STA_TUNE && sta_probe(s, now / 1000));
    softap_receive(ap, uplink, up, 0, now);
    up = 0;
    size_t n = next(ap, now);
    if (n && downlink[0] == FC_BEACON) {
        assert(meta.rates.rate[0] == basic);
        n = next(ap, now);
    }
    assert(n && downlink[0] == FC_PROBE_RESP && meta.rates.rate[0] == basic);
    if (mode != LEGACY_PEER) {
        assert(parameters(n, HEADER + 12, options & AP_UAPSD));
    }
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    if (options & USE_SCAN) {
        // End the explicit scan and release its copy before authentication.
        uint8_t *saved = malloc(n - STA_FCS);
        assert(saved);
        memcpy(saved, downlink, n - STA_FCS);
        s->probe_sent = false;
        s->deadline_ms = 0;
        assert(sta_join_scanned(s, saved, n - STA_FCS, -48, now / 1000));
        free(saved);
    } else
#endif
    {
        assert(sta_receive(s, downlink, n, now / 1000) == STA_FOUND);
    }
    assert(s->rate == basic);
    for (int i = 0; i < 2; ++i) {
        assert(sta_tick(s, now / 1000) == STA_SEND_REQUEST);
        size_t len = sta_request(s, uplink);
        assert(len);
        if (i) {
            bool rm = s->rrm.supported;
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
            rm |= s->rrm.capable;
#endif
            assert(!!(le16(uplink + HEADER) & RM_CAPABLE) == rm);
        }
        if (i && (options & INTOLERANT)) {
            ie_reader_t r = {uplink + HEADER + 4, len - STA_FCS - HEADER - 4};
            const uint8_t *ie;
            while ((ie = ie_next(&r)) && ie[0] != 45) {}
            assert(ie && ie[1] == 26);
            uplink[(ie - uplink) + 3] |= 0x40;
        }
        if (i && mode == WMM_PEER) {
            static const uint8_t info[] = {221, 7, 0, 0x50, 0xf2, 2, 0, 1, 0x0f};
            uint8_t *end = uplink + len - STA_FCS;
            memcpy(end, info, sizeof(info));
            memcpy(end + sizeof(info), info, sizeof(info));
            softap_receive(ap, uplink, len + 2 * sizeof(info), 0, now);
            end[7] = 2;
            softap_receive(ap, uplink, len + sizeof(info), 0, now);
            assert(!next(ap, now)); // Duplicate and unsupported version.
            end[7] = 1;
            len = dot11_end(uplink, end + sizeof(info));
        }
        uplink[4] ^= 1;
        softap_receive(ap, uplink, len, 0, now);
        uplink[4] ^= 1;
        assert(!next(ap, now));
        softap_receive(ap, uplink, len, 0, now);
        n = next(ap, now);
        assert(n && downlink[0] == (i ? FC_ASSOC_RESP : FC_AUTH));
        assert(!meta.aid);
        for (unsigned r = 0; r <= TX_RETRY_LIMIT; ++r) {
            assert(meta.rates.rate[r] == basic);
        }
        if (i) {
            assert(parameters(n, HEADER + 6, options & AP_UAPSD) == (mode != LEGACY_PEER));
        }
        sta_event_t expected = !i ? STA_IDLE : s->security ? STA_HANDSHAKE : STA_CONNECTED;
        assert(sta_receive(s, downlink, n, now / 1000) == expected);
    }
    assert(s->aid && s->phase == (s->security ? STA_SECURING : STA_ASSOCIATED));
}

static void join_at(softap_t *ap, station_t *s, const uint8_t *addr, int64_t now,
                    const uint8_t *pmk, peer_mode_t mode, uint8_t basic, unsigned options)
{
    join_named(ap, s, addr, now, pmk, mode, basic, options, lab.ssid);
}

static void join_as(softap_t *ap, station_t *s, const uint8_t *addr, int64_t now,
                    const uint8_t *pmk, peer_mode_t mode)
{
    join_at(ap, s, addr, now, pmk, mode, TX_CCK_1, 0);
}

static void join(softap_t *ap, station_t *s, const uint8_t *addr, int64_t now, const uint8_t *pmk)
{
    join_as(ap, s, addr, now, pmk, LEGACY_PEER);
}

static size_t exchange(softap_t *ap, station_t *s, int64_t now)
{
    uint8_t eth[STA_MAX_ETHERNET] = {0};
    memcpy(eth, s->bssid, 6);
    memcpy(eth + 6, s->mac, 6);
    eth[12] = 8;
    for (size_t i = 14; i < sizeof(eth); ++i) {
        eth[i] = (uint8_t)i;
    }
    size_t len = sta_encapsulate(s, eth, sizeof(eth), uplink);
    assert(len);
    if (s->security) {
        assert(uplink[1] & PROTECTED);
        uplink[len - STA_FCS - 1] ^= 1;
        softap_receive(ap, uplink, len, 0, now);
        assert(!delivered.bytes);
        uplink[len - STA_FCS - 1] ^= 1;
    }
    softap_receive(ap, uplink, len, 0, now);
    check_packet(eth, sizeof(eth));
    uplink[1] |= RETRY;
    softap_receive(ap, uplink, len, 0, now);
    assert(!delivered.bytes);
    memcpy(eth, s->mac, 6);
    memcpy(eth + 6, s->bssid, 6);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    size_t n = next(ap, now);
    assert(n && sta_receive(s, downlink, n, now / 1000) == STA_DATA);
    assert(meta.aid == s->aid);
    assert(s->ht.mcs ? (meta.rates.rate[0] & 0x17) == TX_HT + 3
                     : tx_half_mbps(meta.rates.rate[0]) == 48);
    if (s->security) {
        assert(meta.key_slot == 3 + s->aid && (downlink[1] & PROTECTED));
    }
    check_packet(eth, sizeof(eth));
    memset(eth, 0xff, 6);
    assert(softap_ethernet(ap, eth, 60) == SOFTAP_TX_QUEUED);
    n = next(ap, now);
    assert(n && sta_receive(s, downlink, n, now / 1000) == STA_DATA);
    assert(!meta.aid && !meta.rates.rate[0]);
    if (s->security) {
        assert((meta.key_slot == 1 || meta.key_slot == 2) && (downlink[1] & PROTECTED));
    }
    check_packet(eth, 60);
    return n;
}

static void beacon_timing(void)
{
    softap_config_t cfg = lab;
    cfg.beacon_interval = 200;
    cfg.dtim_period = 3;
    softap_t *ap = softap_create(&cfg);
    assert(ap);
    station_t s;
    join(ap, &s, phone, 1000, NULL);
    assert(s.beacon_interval_tu == 200);
    const int64_t period = 200 * 1024;
    assert(softap_next_beacon(ap) == period);
    size_t n = sta_null_data(&s, uplink, true);
    softap_receive(ap, uplink, n, 0, 5000);
    uint8_t eth[64] = {0};
    memset(eth, 0xff, 6);
    memcpy(eth + 6, lab.mac, 6);
    eth[12] = 8;
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    assert(!next(ap, period - 1));
    for (int slot = 1; slot <= 3; ++slot) {
        int64_t now = slot * period;
        n = next(ap, now);
        assert(n && sta_receive(&s, downlink, n, now / 1000) == STA_IDLE);
        assert(tim.interval_tu == 200 && tim.count == 3 - slot && tim.period == 3);
        assert(tim.group == (slot == 3));
        if (slot == 3) {
            assert(next(ap, now) && is_broadcast(downlink + RA));
        }
        assert(!next(ap, now));
    }
    // Missing a beacon should advance the DTIM phase, without a burst.
    n = next(ap, 5 * period + 700);
    assert(n && sta_receive(&s, downlink, n, 1025) == STA_IDLE);
    assert(tim.count == 1 && !next(ap, 6 * period - 1));
    sta_deinit(&s);
    softap_destroy(ap);

    cfg.beacon_interval = 60000;
    ap = softap_create(&cfg);
    assert(ap && next(ap, 0) && le16(downlink + HEADER + 8) == 60000);
    int64_t deadline = 256LL * 60000 * 1024;
    assert(!softap_switch_due(ap, 1, 255, 1));
    assert(!softap_switch_due(ap, 1, 255, deadline - 1));
    assert(softap_switch_due(ap, 1, 255, deadline));
    softap_destroy(ap);
    puts("PASS  Configured AP interval, DTIM-only group delivery, missed beacons and long CSA");
}

static softap_t *sleep_ap;

static void ps_poll(rx_phy_t phy, const uint8_t *f, size_t len, size_t stripped)
{
    assert(!phy.ht && !stripped && len == 20);
    softap_receive(sleep_ap, f, len, stripped, SOFTAP_BEACON_US + 1);
}

static void receive_fragments(bool qos)
{
#ifdef CONFIG_CEDARMAC_FRAGMENT
    const bool reassemble = true;
#else
    const bool reassemble = false;
#endif
    softap_config_t cfg = lab;
    cfg.ht20 = cfg.wmm = qos;
    softap_t *ap = softap_create(&cfg);
    station_t s;
    join_as(ap, &s, phone, 1000, NULL, qos ? HT_PEER : LEGACY_PEER);
    uint8_t eth[STA_MAX_ETHERNET] = {[12] = 8};
    for (unsigned i = 14; i < sizeof(eth); ++i) {
        eth[i] = i;
    }
    uint8_t piece[STA_MAX_TX];
    unsigned header = qos ? QOS_HEADER : HEADER;
    for (unsigned down = 0; down < 2; ++down) {
        memcpy(eth, down ? s.mac : lab.mac, 6);
        memcpy(eth + 6, down ? lab.mac : s.mac, 6);
        if (down) {
            assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
            assert(next(ap, 4000) == header + 1508 + STA_FCS);
        } else {
            assert(sta_encapsulate(&s, eth, sizeof(eth), uplink) == header + 1508 + STA_FCS);
        }
        const uint8_t *source = down ? downlink : uplink;
        // Both builds receive the same three pieces and their retries.
        // Only a receiver with reassembly can deliver the complete MSDU.
        unsigned offset = 0;
        for (int i = 0; i < 3; ++i) {
            unsigned amount = ((unsigned[]){754, 753, 1})[i];
            memcpy(piece, source, header);
            memcpy(piece + header, source + header + offset, amount);
            offset += amount;
            put16(piece + SEQUENCE, 0x1230 | i);
            if (i != 2) {
                piece[1] |= MORE_FRAG;
            }
            size_t n = dot11_end(piece, piece + header + amount);
            for (int copy = 0; copy < 2; ++copy) {
                bool complete = reassemble && !copy && i == 2;
                if (down) {
                    assert(sta_receive(&s, piece, n, 6 + i) == (complete ? STA_DATA : STA_IDLE));
                    assert(sta_rx_pending(&s) == (reassemble && i != 2));
                } else {
                    assert(softap_receive(ap, piece, n, 0, 2000 + i) == (complete ? s.aid : 0));
                }
                if (complete) {
                    check_packet(eth, sizeof(eth));
                } else {
                    assert(!delivered.bytes);
                }
                piece[1] |= RETRY;
            }
        }
        // An ordinary unfragmented packet must work with either policy.
        if (down) {
            assert(sta_receive(&s, source, header + 1508 + STA_FCS, 10) == STA_DATA);
        } else {
            assert(softap_receive(ap, source, header + 1508 + STA_FCS, 0, 3000) == s.aid);
        }
        check_packet(eth, sizeof(eth));
    }
#ifdef CONFIG_CEDARMAC_FRAGMENT
    cedarmac_ap_stats_t stats;
    assert(s.reassembled == 1 && softap_peer_stats(ap, s.aid, &stats) && stats.reassembled == 1);
#endif
    sta_deinit(&s);
    softap_destroy(ap);
}

static void power_save(softap_t *ap, station_t *s)
{
    sleep_ap = ap;
    uint8_t eth[64] = {0};
    memcpy(eth, s->mac, 6);
    memcpy(eth + 6, lab.mac, 6);
    eth[12] = 8;
    size_t n = sta_null_data(s, uplink, true);
    softap_receive(ap, uplink, n, 0, 5000);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    memset(eth, 0xff, 6);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED && !next(ap, 6000));
    int64_t now = SOFTAP_BEACON_US;
    n = next(ap, now);
    assert(n && sta_receive(s, downlink, n, now / 1000) == STA_IDLE);
    assert(tim.period == 1 && tim.unicast && tim.group);
    assert(next(ap, now) && is_broadcast(downlink + RA) && !next(ap, now));
    uint8_t raw[RX_PREFIX + 20] = {[3] = 0x10, [RX_PREFIX] = 20};
    uint8_t *p = raw + RX_PREFIX + 4;
    p[0] = 0xa4;
    memcpy(p + RA, lab.mac, 6);
    memcpy(p + TA, s->mac, 6);
    put16(p + 2, 0xc000 | (s->aid + 1));
    assert(rx_unpack(raw, sizeof(raw), ps_poll) && !next(ap, now));
    put16(p + 2, 0xc000 | s->aid);
    for (int i = 0; i < 3; ++i) {
        assert(rx_unpack(raw, sizeof(raw), ps_poll));
        assert(next(ap, now) && downlink[0] == (i < 2 ? FC_DATA : FC_NULL));
        assert(!!(downlink[1] & 0x20) == (i == 0) && !next(ap, now));
    }
    puts("PASS  SoftAP TIM, buffered group delivery, PS-Poll AID and More Data handling");
}

static size_t reply(softap_t *ap, int64_t now)
{
    size_t n;
    do {
        n = next(ap, now);
    } while (n && downlink[0] == FC_BEACON);
    return n;
}

// An AP that restarted no longer knows its stations. Tell them.
static void forgotten_station(void)
{
    softap_t *old = softap_create(&lab), *ap = softap_create(&lab);
    station_t s;
    assert(old && ap);
    join(old, &s, phone, 1000, NULL);
    softap_destroy(old);
    static const uint8_t types[] = {FC_DATA, FC_QOS_DATA, FC_NULL, FC_QOS_NULL, 0xa4};
    int64_t now = 1000000;
    for (unsigned i = 0; i < sizeof(types); ++i, now += 100000) {
        uint8_t f[64] = {0};
        bool poll = types[i] == 0xa4;
        dot11_start(&s, f, types[i], poll ? 0 : TO_DS, lab.mac);
        size_t len = (poll ? 16 : 40) + STA_FCS;
        softap_receive(ap, f, len, 0, now);
        size_t n = reply(ap, now);
        assert(n == HEADER + 2 + STA_FCS && downlink[0] == FC_DEAUTH && downlink[HEADER] == 7);
        assert(!memcmp(downlink + RA, phone, 6));
        // At most one answer per 100 ms, and none for other traffic.
        softap_receive(ap, f, len, 0, now + 99999);
        assert(!reply(ap, now + 99999));
    }
    uint8_t f[64] = {0};
    dot11_start(&s, f, FC_DATA, FROM_DS, lab.mac);
    softap_receive(ap, f, 40 + STA_FCS, 0, now);
    dot11_start(&s, f, FC_DATA, TO_DS, lab.mac);
    f[RA + 5] ^= 1;
    softap_receive(ap, f, 40 + STA_FCS, 0, now);
    assert(!reply(ap, now));
    // The station acts on the answer and can join again.
    f[RA + 5] ^= 1;
    softap_receive(ap, f, 40 + STA_FCS, 0, now);
    size_t n = reply(ap, now);
    assert(n && sta_receive(&s, downlink, n, now / 1000) == STA_DISCONNECTED && s.reason == 7);
    sta_deinit(&s);
    join(ap, &s, phone, now + 1000, NULL);
    assert(!reply(ap, now + 200000)); // Only a due beacon.
    exchange(ap, &s, now + 200000);
    assert(!reply(ap, now + 200000));
    sta_deinit(&s);
    softap_destroy(ap);
    puts("PASS  An AP tells stations it does not know to join again, at a limited rate");
}

static void clients(void)
{
    softap_t *ap = softap_create(&lab);
    station_t s[4];
    assert(ap);
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t addr[6];
        memcpy(addr, phone, 6);
        addr[5] += i;
        join(ap, &s[i], addr, 1000 + i, NULL);
        assert(online == i + 1 && s[i].aid == i + 1);
        exchange(ap, &s[i], 2000 + i);
    }
    assert(!left);
    power_save(ap, s);
    uint8_t *p = uplink;
    dot11_start(s, p, FC_DEAUTH, 0, lab.mac);
    put16(p + 24, 3);
    softap_receive(ap, p, 26 + STA_FCS, 0, 110000);
    assert(left == 1 && softap_epoch(ap) == 1);
    join(ap, s, phone, 120000, NULL);
    assert(s->aid == 1 && online == 5);
    softap_client_t info;
    assert(!softap_client(ap, 0, &info) && !softap_client(ap, 5, &info));
    assert(softap_client(ap, s->aid, &info) && info.online && info.associated);
    assert(!memcmp(info.mac, phone, 6) && !info.ht && info.rates);
    softap_set_inactive(ap, 10);
    softap_tick(ap, 10119999);
    assert(left == 4 && softap_client(ap, 1, &info));
    softap_tick(ap, 10120000);
    assert(!softap_client(ap, 1, &info));
    assert(left == 5);
    sta_set_inactive(s, 12);
    assert(s->deadline_ms == 12120);
    sta_set_inactive(s, 3);
    assert(s->deadline_ms == 3120);
    assert(sta_tick(s, 3119) == STA_IDLE);
    assert(sta_tick(s, 3120) == STA_DISCONNECTED);
    softap_destroy(ap);
    puts("PASS  Four isolated SoftAP clients, full MTU both ways, duplicate filtering, leave and reconnect");
    puts("PASS  Associated client snapshots and live station and AP inactivity deadlines");
}

static void admission(void)
{
    softap_config_t cfg = lab;
    cfg.max_clients = 1;
    softap_t *ap = softap_create(&cfg);
    station_t s;
    assert(ap && sta_init(&s, phone, lab.ssid, lab.channel));
    assert(sta_tick(&s, 0) == STA_TUNE);
    size_t n = next(ap, 0);
    assert(n && sta_receive(&s, downlink, n, 0) == STA_FOUND);
    assert(sta_tick(&s, 0) == STA_SEND_REQUEST);
    n = sta_request(&s, uplink);
    softap_receive(ap, uplink, n, 0, 1);
    size_t reply = next(ap, 1);
    assert(reply && sta_receive(&s, downlink, reply, 0) == STA_IDLE);
    ++uplink[TA + 5];
    softap_receive(ap, uplink, n, 0, 2);
    assert(next(ap, 2) && downlink[0] == FC_AUTH && le16(downlink + HEADER + 4) == 17);

    assert(sta_tick(&s, 0) == STA_SEND_REQUEST);
    n = sta_request(&s, uplink);
    uint8_t *end = uplink + n - STA_FCS;
    unsigned before = online;
    // A truncated optional element or a second SSID/rate set invalidates the request.
    for (size_t i = 0; i < 3; ++i) {
        end[0] = (uint8_t[]){0, 1, 50}[i];
        end[1] = 1;
        end[2] = 2;
        softap_receive(ap, uplink, n + 2, 0, 3);
        softap_receive(ap, uplink, n + 3, 0, 3);
        assert(!next(ap, 3));
    }
    uint8_t *basic = uplink + HEADER + 4 + 2 + s.ssid_len + 2;
    assert(*basic == 0x82);
    *basic = 12;
    softap_receive(ap, uplink, n, 0, 4);
    assert(next(ap, 4) && downlink[0] == FC_ASSOC_RESP && le16(downlink + HEADER + 2) == 18);
    assert(online == before);
    *basic = 0x82;
    for (int retry = 0; retry < 2; ++retry) {
        softap_receive(ap, uplink, n, 0, 5);
        assert(next(ap, 5) && !le16(downlink + HEADER + 2));
        assert(online == before + 1 && le16(downlink + HEADER + 4) == 0xc001);
        uplink[1] |= RETRY;
    }
    softap_destroy(ap);
    puts("PASS  SoftAP admission limit, malformed elements, basic rates and duplicate association");
}

static void unicast_rate(softap_t *ap, station_t *s, unsigned half_mbps)
{
    uint8_t packet[64] = {0};
    memcpy(packet, s->mac, 6);
    memcpy(packet + 6, lab.mac, 6);
    packet[12] = 8;
    assert(softap_ethernet(ap, packet, sizeof(packet)) == SOFTAP_TX_QUEUED);
    assert(next(ap, 9000) && meta.aid == s->aid);
    assert(tx_half_mbps(meta.rates.rate[0]) == half_mbps);
    assert(!meta.rates.rate[TX_RETRY_LIMIT]);
}

static void rate_selection(void)
{
    softap_t *ap = softap_create(&lab);
    station_t a, b;
    join(ap, &a, phone, 1000, NULL);
    join(ap, &b, (const uint8_t[]){2, 3, 5, 7, 1, 2}, 2000, NULL);
    // Reassociate B with just the four DSSS/CCK basic rates.
    uint8_t *rates = uplink + HEADER + 4 + 2 + b.ssid_len;
    assert(uplink[0] == FC_ASSOC_REQ && rates[0] == 1 && rates[1] == 8);
    rates[1] = 4;
    softap_receive(ap, uplink, dot11_end(uplink, rates + 6), 0, 3000);
    assert(next(ap, 3000) && !le16(downlink + HEADER + 2));
    for (unsigned i = 0; i < 32; ++i) {
        unicast_rate(ap, &a, 48);
        softap_tx_complete(ap, &meta, 0, true);
        if (i < 2) {
            unicast_rate(ap, &b, 22);
            softap_tx_complete(ap, &meta, 3, false);
        }
    }
    unicast_rate(ap, &a, 72);
    unicast_rate(ap, &b, 11);
    softap_tx_t old = meta;
    dot11_start(&b, uplink, FC_DEAUTH, 0, lab.mac);
    put16(uplink + HEADER, 3);
    softap_receive(ap, uplink, HEADER + 2 + STA_FCS, 0, 10000);
    join(ap, &b, (const uint8_t[]){2, 3, 5, 7, 1, 3}, 11000, NULL);
    assert(b.aid == old.aid && old.epoch != softap_epoch(ap));
    softap_tx_complete(ap, &old, 3, false);
    unicast_rate(ap, &b, 48);
    softap_tx_complete(ap, &meta, 3, false);
    unicast_rate(ap, &b, 48);
    unicast_rate(ap, &a, 72);
    softap_destroy(ap);
    puts("PASS  SoftAP independent 11b/g rates, per-client ACK feedback and AID reuse");
}

static void ofdm(void)
{
    softap_config_t cfg = lab;
    cfg.disable_11b = true;
    for (unsigned ht = 0; ht < 2; ++ht) {
        cfg.wmm = cfg.ht20 = ht;
        softap_t *ap = softap_create(&cfg);
        station_t s;
        join_at(ap, &s, phone, 1000, NULL, ht ? HT_PEER : LEGACY_PEER, TX_OFDM_6, 0);
        assert(s.supported_rates == TX_OFDM_MASK);
        softap_client_t client;
        assert(softap_client(ap, s.aid, &client) && client.rates == (TX_OFDM_MASK | 15));
        // The same client cannot reassociate with only 11b rates.
        uint8_t *rates = uplink + HEADER + 4 + 2 + s.ssid_len;
        assert(uplink[0] == FC_ASSOC_REQ && rates[0] == 1 && rates[1] == 8);
        rates[1] = 4;
        softap_receive(ap, uplink, dot11_end(uplink, rates + 6), 0, 2000);
        assert(next(ap, 2000) && le16(downlink + HEADER + 2) == 18);
        uint8_t packet[64] = {0};
        memcpy(packet, s.mac, 6);
        memcpy(packet + 6, lab.mac, 6);
        packet[12] = 8;
        for (unsigned i = 0; i < 24; ++i) {
            assert(softap_ethernet(ap, packet, sizeof(packet)) == SOFTAP_TX_QUEUED && next(ap, 3000));
            assert(meta.aid == s.aid && meta.rates.rate[TX_RETRY_LIMIT] == TX_OFDM_6);
            unsigned last = tx_retry_limit(meta.rates);
            for (unsigned r = 0; r <= last; ++r) {
                assert(tx_attempt_rate(meta.rates, r, sizeof(packet)) >= 8);
            }
            softap_tx_complete(ap, &meta, last, false);
        }
        assert(ht ? (meta.rates.rate[0] & 0x17) == TX_HT : meta.rates.rate[0] == TX_OFDM_6);
        memset(packet, 255, 6);
        assert(softap_ethernet(ap, packet, sizeof(packet)) == SOFTAP_TX_QUEUED && next(ap, 4000));
        assert(!meta.aid && meta.rates.rate[0] == TX_OFDM_6);
        sta_deinit(&s);
        softap_destroy(ap);
    }
    puts("PASS  SoftAP 6 Mbps management and group traffic, 11g and HT20 fallback without 11b");
}

static uint8_t sae_pmkid[16];

static void handshake_at(softap_t *ap, station_t *s, bool correct, int64_t us)
{
    unsigned before = online;
    for (unsigned turn = 0; turn < (correct ? 2u : 1u); ++turn) {
        softap_tick(ap, us);
        size_t n = next(ap, us);
        assert(n > 36 && downlink[0] == FC_DATA && downlink[1] == FROM_DS);
        assert(!meta.aid && !meta.rates.rate[0]);
        assert(downlink[30] == 0x88 && downlink[31] == 0x8e);
        if (!turn && personal_uses_sae(s->security)) {
            // Message 1 carries the SAE PMKID in its key data element.
            const uint8_t kde[] = {221, 20, 0, 0x0f, 0xac, 4};
            const uint8_t *id = downlink + n - STA_FCS - sizeof(sae_pmkid);
            assert(!memcmp(id - sizeof(kde), kde, sizeof(kde)));
            memcpy(sae_pmkid, id, sizeof(sae_pmkid));
        }
        assert(sta_receive(s, downlink, n, us / 1000) == (turn ? STA_CONNECTED : STA_IDLE));
        assert(up > 36 && uplink[0] == FC_DATA && uplink[1] == TO_DS);
        assert(online == before);
        softap_receive(ap, uplink, up, 0, us + 100);
        up = 0;
        us += 200;
    }
    softap_tick(ap, us);
    assert(online == before + correct);
    assert((s->phase == STA_ASSOCIATED) == correct);
}

static void handshake(softap_t *ap, station_t *s, bool correct)
{
    handshake_at(ap, s, correct, 5000);
}

#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
// Observe the release of the private SoftAP buffer without exposing
// its contents or adding test hooks to the firmware.
static unsigned partial_releases;
void __real_fragment_clear(fragment_rx_t **slot);
void __wrap_fragment_clear(fragment_rx_t **slot)
{
    partial_releases += *slot != NULL;
    __real_fragment_clear(slot);
    assert(!*slot);
}

static void send_fragments(bool qos, bool secure)
{
    const uint8_t pmk[32] = {7, 1, 3};
    softap_config_t cfg = lab;
    cfg.pmk = secure ? pmk : NULL;
    cfg.ht20 = cfg.wmm = qos;
    unsigned overhead = (qos ? QOS_HEADER : HEADER) + STA_FCS + (secure ? 16 : 0);
    cfg.fragment_threshold = overhead + 500;
    softap_t *ap = softap_create(&cfg);
    station_t s;
    join_as(ap, &s, phone, 1000, cfg.pmk, qos ? HT_PEER : LEGACY_PEER);
    s.fragment_threshold = cfg.fragment_threshold;
    if (secure) {
        handshake(ap, &s, true);
    }
    uint8_t eth[1507] = {[12] = 8}; // LLC payload of 1501, final piece of one byte.
    for (unsigned i = 14; i < sizeof(eth); ++i) {
        eth[i] = i;
    }
    for (unsigned down = 0; down < 2; ++down) {
        memcpy(eth, down ? s.mac : lab.mac, 6);
        memcpy(eth + 6, down ? lab.mac : s.mac, 6);
        uint8_t *f = down ? downlink : uplink;
        size_t n;
        if (down) {
            assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
            n = next(ap, 8000);
        } else {
            n = sta_encapsulate(&s, eth, sizeof(eth), f);
        }
        if (!down || !qos) {
            put16(f + SEQUENCE, 0x3a10);
        }
        uint16_t first = le16(f + SEQUENCE);
        for (unsigned i = 0; i < 4; ++i) {
            bool more = i < 3;
            assert(n == overhead + (more ? 500 : 1) && !!(f[1] & MORE_FRAG) == more);
            assert(le16(f + SEQUENCE) == first + i && !!(f[1] & PROTECTED) == secure);
            for (unsigned copy = 0; copy < 2; ++copy) {
                bool done = !more && !copy;
                if (down) {
                    assert(sta_receive(&s, f, n, 8 + i) == (done ? STA_DATA : STA_IDLE));
                } else {
                    assert(softap_receive(ap, f, n, 0, 7000 + i) == (done ? s.aid : 0));
                }
                if (done) {
                    check_packet(eth, sizeof(eth));
                } else {
                    assert(!delivered.bytes);
                }
                f[1] |= RETRY;
            }
            n = down ? softap_next_fragment(ap, &meta, f, true) : sta_next_fragment(&s, f);
        }
        assert(!n && !s.tx_fragment);
    }
    // A failed downlink must release its staged bytes before the next packet.
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    assert(next(ap, 9000) == cfg.fragment_threshold);
    assert(!softap_next_fragment(ap, &meta, downlink, false));
    assert(!softap_next_fragment(ap, &meta, downlink, true));
    assert(softap_ethernet(ap, eth, 64) == SOFTAP_TX_QUEUED);
    size_t n = next(ap, 9100);
    assert(n && sta_receive(&s, downlink, n, 14) == STA_DATA);
    check_packet(eth, 64);

    // Leave an ordinary transfer incomplete in each direction, then
    // close the link. Neither partial packet may survive disconnection.
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    n = next(ap, 15000);
    assert(n == cfg.fragment_threshold && sta_receive(&s, downlink, n, 15) == STA_IDLE);
    assert(s.fragment && !softap_next_fragment(ap, &meta, downlink, false));
    memcpy(eth, lab.mac, 6);
    memcpy(eth + 6, s.mac, 6);
    n = sta_encapsulate(&s, eth, sizeof(eth), uplink);
    assert(n == cfg.fragment_threshold && !softap_receive(ap, uplink, n, 0, 16000));
    unsigned before = partial_releases;
    assert(softap_disconnect(ap, s.aid) && partial_releases == before + 1);
    assert(sta_link_lost(&s, 17) == STA_DISCONNECTED && partial_releases == before + 2);
    assert(!s.fragment && !s.tx_fragment && !delivered.bytes);
    sta_deinit(&s);
    softap_destroy(ap);
}
#endif

#ifdef CONFIG_CEDARMAC_KEY_SPLIT
static void large_ap(void)
{
    softap_config_t cfg = lab;
    cfg.pmk = (const uint8_t[32]){1, 6, 7};
    cfg.max_clients = WMAC_SHARED_KEYS;
    assert(!softap_create(&cfg));
    assert(wmac_partition_keys(0));
    softap_t *ap = softap_create(&cfg);
    assert(ap);
    station_t sta[WMAC_SHARED_KEYS];
    for (unsigned i = 0; i < WMAC_SHARED_KEYS; ++i) {
        uint8_t client[6] = {2, 9, 8, 7, 6, i};
        join(ap, &sta[i], client, 1000 + i * 2000, cfg.pmk);
        assert(sta[i].aid == i + 1);
        handshake_at(ap, &sta[i], true, 1500 + i * 2000);
        exchange(ap, &sta[i], 2000 + i * 2000);
    }
    station_t *last = &sta[WMAC_SHARED_KEYS - 1];
    size_t n = sta_null_data(last, uplink, true);
    softap_receive(ap, uplink, n, 0, 40000);
    uint8_t eth[64] = {[12] = 8};
    memcpy(eth, last->mac, 6);
    memcpy(eth + 6, lab.mac, 6);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    assert(!next(ap, 50000));
    n = next(ap, SOFTAP_BEACON_US);
    assert(n && downlink[0] == FC_BEACON);
    for (unsigned i = 0; i < WMAC_SHARED_KEYS; ++i) {
        assert(sta_receive(&sta[i], downlink, n, 103) == STA_IDLE);
        assert(tim.unicast == (&sta[i] == last));
    }
    uint8_t poll[20] = {0xa4};
    memcpy(poll + RA, lab.mac, 6);
    memcpy(poll + TA, last->mac, 6);
    put16(poll + 2, 0xc000 | last->aid);
    softap_receive(ap, poll, sizeof(poll), 0, SOFTAP_BEACON_US + 1);
    n = next(ap, SOFTAP_BEACON_US + 2);
    assert(n && meta.aid == last->aid && sta_receive(last, downlink, n, 104) == STA_DATA);
    check_packet(eth, sizeof(eth));
    for (unsigned i = 0; i < WMAC_SHARED_KEYS; ++i) {
        sta_deinit(&sta[i]);
    }
    softap_destroy(ap);
    assert(wmac_partition_keys(WMAC_DEFAULT_NOW));
    puts("PASS  Ten WPA2 clients, two-octet beacon bitmap and protected delivery after PS-Poll");
}
#endif

static void queue_ip(softap_t *ap, station_t *s, uint8_t tid)
{
    uint8_t ip[64] = {[12] = 8, [14] = 0x45, [15] = tid << 5};
    memcpy(ip, s->mac, 6);
    memcpy(ip + 6, lab.mac, 6);
    assert(softap_ethernet(ap, ip, sizeof(ip)) == SOFTAP_TX_QUEUED);
}

#ifdef CONFIG_CEDARMAC_AP_AIRTIME
static int64_t admission_time;

static int64_t test_clock(void)
{
    return admission_time;
}

static void rate_limits(void)
{
    softap_config_t cfg = lab;
    cfg.clock_us = test_clock;
    softap_t *ap = softap_create(&cfg);
    station_t a, b;
    join(ap, &a, phone, 1000, NULL);
    join(ap, &b, (const uint8_t[]){2, 7, 8, 9, 10, 11}, 2000, NULL);
    cedarmac_ap_stats_t stats;
    assert(softap_peer_stats(ap, a.aid, &stats));
    uint32_t session = stats.association;
    assert(!softap_peer_limit(ap, 0, session, 128) &&
           !softap_peer_limit(ap, b.aid, session, 128));
    admission_time = 3000;
    assert(softap_peer_limit(ap, a.aid, session, 128));
    uint8_t packet[STA_MAX_ETHERNET] = {[12] = 8};
    memcpy(packet, a.mac, 6);
    memcpy(packet + 6, lab.mac, 6);
    for (int i = 0; i < 4; ++i) {
        assert(softap_ethernet(ap, packet, sizeof(packet)) == SOFTAP_TX_QUEUED);
        assert(next(ap, 3000 + i) && meta.aid == a.aid);
    }
    assert(softap_ethernet(ap, packet, 64) == SOFTAP_TX_DROPPED);
    queue_ip(ap, &b, 0);
    assert(next(ap, 4000) && meta.aid == b.aid);
    // 64 bytes at 128 kbit/s need exactly 4 ms. A repeated setting
    // cannot replenish the burst, and failed admissions take no credit.
    admission_time += 3999;
    assert(softap_peer_limit(ap, a.aid, session, 128));
    assert(softap_ethernet(ap, packet, 64) == SOFTAP_TX_DROPPED);
    ++admission_time;
    assert(softap_ethernet(ap, packet, 64) == SOFTAP_TX_QUEUED);
    assert(next(ap, 7000) && meta.aid == a.aid);
    assert(softap_peer_stats(ap, a.aid, &stats) && stats.limit_kbps == 128 &&
           stats.limited == 2 && stats.accepted == 5 && !stats.dropped_full && !stats.deferred);
    assert(softap_peer_limit(ap, a.aid, session, UINT32_MAX));
    admission_time = INT64_MAX;
    assert(softap_ethernet(ap, packet, sizeof(packet)) == SOFTAP_TX_QUEUED);
    assert(next(ap, 8000) && meta.aid == a.aid);
    assert(softap_peer_limit(ap, a.aid, session, 0));
    assert(softap_peer_limit(ap, a.aid, session, 1));
    unsigned old = a.aid;
    assert(softap_disconnect(ap, old));
    assert(next(ap, 9000) && downlink[0] == FC_DEAUTH);
    assert(!softap_peer_limit(ap, old, session, 0));
    join(ap, &a, phone, 10000, NULL);
    assert(a.aid == old && !softap_peer_limit(ap, old, session, 128));
    assert(softap_peer_stats(ap, old, &stats) && !stats.limit_kbps && !stats.limited);
    sta_deinit(&a);
    sta_deinit(&b);
    softap_destroy(ap);
    puts("PASS  Per-association downlink cap, bounded burst, exact refill, independent peer and AID reuse");
}

static void airtime_sharing(void)
{
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = true;
    softap_t *ap = softap_create(&cfg);
    station_t a, b;
    join_as(ap, &a, phone, 1000, NULL, HT_PEER);
    join_as(ap, &b, (const uint8_t[]){2, 7, 8, 9, 10, 11}, 2000, NULL, HT_PEER);
    uint8_t large[1500] = {[12] = 8, [14] = 0x45};
    memcpy(large, a.mac, 6);
    memcpy(large + 6, lab.mac, 6);
    // Keep both peers backlogged with the same access category. A gets
    // long frames and a retry on its first transmission, B short frames.
    for (int i = 0; i < 2; ++i) {
        assert(softap_ethernet(ap, large, sizeof(large)) == SOFTAP_TX_QUEUED);
        queue_ip(ap, &b, 0);
    }
    uint64_t cost_a = 0, cost_b = 0;
    uint32_t largest = 0;
    for (int i = 0; i < 192; ++i) {
        size_t len = next(ap, 3000 + i);
        assert(len && meta.wire_len == len && meta.ac == WMM_BEST_EFFORT);
        if (cost_a != cost_b) {
            assert(meta.aid == (cost_a < cost_b ? a.aid : b.aid));
        }
        unsigned retries = !i;
        uint32_t cost = 0;
        for (unsigned attempt = 0; attempt <= retries; ++attempt) {
            uint8_t rate = tx_attempt_rate(meta.rates, attempt, len);
            cost += tx_airtime_us(rate, false, len);
            softap_tx_submission(ap, &meta, attempt, true);
        }
        softap_tx_complete(ap, &meta, retries, true);
        if (cost > largest) {
            largest = cost;
        }
        if (meta.aid == a.aid) {
            cost_a += cost;
            assert(softap_ethernet(ap, large, sizeof(large)) == SOFTAP_TX_QUEUED);
        } else {
            assert(meta.aid == b.aid);
            cost_b += cost;
            queue_ip(ap, &b, 0);
        }
        assert(cost_a <= cost_b + largest && cost_b <= cost_a + largest);
    }
    cedarmac_ap_stats_t first, second;
    assert(softap_peer_stats(ap, a.aid, &first) && softap_peer_stats(ap, b.aid, &second));
    assert(first.airtime_us == cost_a && second.airtime_us == cost_b && cost_a && cost_b);
    assert(first.retries == 1 && !second.retries && second.acked > first.acked * 2);
    assert(next(ap, 4000));
    softap_tx_submission(ap, &meta, 0, false);
    assert(softap_peer_stats(ap, meta.aid, &first) && first.tx_errors == 1);
    assert(first.airtime_us == (meta.aid == a.aid ? cost_a : cost_b));
    sta_deinit(&a);
    sta_deinit(&b);
    softap_destroy(ap);
    puts("PASS  SoftAP shares airtime within a class and charges retries but skips failed DMA starts");
}
#endif

static void downlink_burst(void)
{
    softap_t *ap = softap_create(&lab);
    station_t a, b;
    assert(ap);
    join(ap, &a, phone, 1000, NULL);
    join(ap, &b, (const uint8_t[]){2, 8, 7, 4, 5, 6}, 2000, NULL);

    uint8_t eth[STA_MAX_ETHERNET] = {[12] = 8};
    memcpy(eth, a.mac, 6);
    memcpy(eth + 6, lab.mac, 6);
    // Simulate a TCP window arriving faster than the radio drains it.
    // The producer retries the same packet after a completion.
    for (unsigned i = 0; i < 16; ++i) {
        eth[14] = i;
        if (i >= 4) {
            assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_DEFERRED);
            assert(next(ap, 3000 + i) && meta.aid == a.aid);
            assert(downlink[HEADER + 8] == i - 4);
        }
        assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    }
    // A full sleeping peer must not hold packets for other destinations.
    size_t n = sta_null_data(&a, uplink, true);
    softap_receive(ap, uplink, n, 0, 4000);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_DROPPED);
    memcpy(eth, b.mac, 6);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    assert(next(ap, 4100) && meta.aid == b.aid && !next(ap, 4200));
    n = sta_null_data(&a, uplink, false);
    softap_receive(ap, uplink, n, 0, 4300);
    for (unsigned i = 12; i < 16; ++i) {
        assert(next(ap, 4400 + i) && meta.aid == a.aid);
        assert(downlink[HEADER + 8] == i);
    }
    assert(!next(ap, 4500));
    softap_destroy(ap);
    puts("PASS  SoftAP queues an awake client's burst in order and bounds sleeping peers");
}

#ifdef CONFIG_CEDARMAC_AP_STATS
static void peer_stats(void)
{
    softap_t *ap = softap_create(&lab);
    station_t a, b;
    const uint8_t second[] = {2, 7, 8, 9, 10, 11};
    cedarmac_ap_stats_t s;
    assert(ap && !softap_peer_stats(ap, 1, &s));
    join(ap, &a, phone, 1000, NULL);
    join(ap, &b, second, 2000, NULL);
    assert(!softap_peer_stats(ap, 0, &s) && !softap_peer_stats(ap, a.aid, NULL));
    uint8_t eth[64] = {[12] = 8};
    memcpy(eth, phone, 6);
    memcpy(eth + 6, lab.mac, 6);
    size_t n = sta_null_data(&a, uplink, true);
    softap_receive(ap, uplink, n, 0, 3000);
    for (int i = 0; i < 4; ++i) {
        assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    }
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_DROPPED);
    assert(softap_peer_stats(ap, a.aid, &s) && s.depth == 4 && s.peak == 4);
    assert(s.asleep && s.accepted == 4 && s.buffered == 4 && s.dropped_full == 1);
    int64_t now = SOFTAP_BEACON_US;
    n = next(ap, now);
    assert(n && downlink[0] == FC_BEACON && sta_receive(&a, downlink, n, now / 1000) == STA_IDLE);
    assert(tim.unicast && meta.tim == (1u << a.aid));
    softap_tx_submission(ap, &meta, 0, false);
    assert(softap_peer_stats(ap, a.aid, &s) && !s.tim_beacons);
    now += SOFTAP_BEACON_US;
    assert(next(ap, now) && downlink[0] == FC_BEACON);
    softap_tx_submission(ap, &meta, 0, true);
    assert(softap_peer_stats(ap, b.aid, &s) && !s.tim_beacons && !s.accepted);
    assert(softap_peer_stats(ap, a.aid, &s) && s.tim_beacons == 1);
    uint8_t poll[20] = {0xa4};
    memcpy(poll + RA, lab.mac, 6);
    memcpy(poll + TA, phone, 6);
    put16(poll + 2, 0xc000 | a.aid);
    softap_receive(ap, poll, sizeof(poll), 0, ++now);
    assert(next(ap, ++now) && meta.aid == a.aid);
    softap_tx_submission(ap, &meta, 0, true);
    softap_tx_submission(ap, &meta, 1, true);
    assert(softap_peer_stats(ap, a.aid, &s) && s.in_flight && s.attempts == 2);
    assert(s.depth == 3 && s.retries == 1 && s.polls == 1 && s.poll_releases == 1);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    assert(!softap_quality(ap, 0) && !softap_quality(ap, SOFTAP_MAX_CLIENTS + 1));
    softap_quality_tx(ap, &meta, TX_OFDM_6, 1, true, now);
    assert(softap_quality(ap, a.aid)->tx.rate_100kbps == 60);
    assert(softap_quality(ap, a.aid)->tx_retries == 1 && !softap_quality(ap, b.aid)->tx.time_us);
#endif
    softap_tx_complete(ap, &meta, 1, true);
    assert(softap_peer_stats(ap, a.aid, &s) && s.acked == 1 && !s.in_flight);
    n = sta_null_data(&a, uplink, false);
    softap_receive(ap, uplink, n, 0, ++now);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_DEFERRED);
    assert(next(ap, ++now));
    softap_tx_submission(ap, &meta, 0, true);
    softap_tx_complete(ap, &meta, 0, false);
    assert(next(ap, ++now));
    softap_tx_submission(ap, &meta, 0, false);
    assert(softap_peer_stats(ap, a.aid, &s) && !s.asleep && s.failed == 1);
    assert(s.attempts == 3 && s.deferred == 1 && s.tx_errors == 1 && s.depth == 2);
    assert(next(ap, ++now));
    softap_tx_submission(ap, &meta, 0, true);
    softap_tx_t old = meta;
    assert(softap_disconnect(ap, a.aid) && !softap_peer_stats(ap, a.aid, &s));
    assert(next(ap, ++now) && downlink[0] == FC_DEAUTH);
    join(ap, &a, phone, now + 1000, NULL);
    assert(a.aid == old.aid && softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    assert(next(ap, now + 2000));
    softap_tx_submission(ap, &meta, 0, true);
    softap_tx_complete(ap, &old, 2, true);
    assert(softap_peer_stats(ap, a.aid, &s) && s.association != old.association);
    assert(s.accepted == 1 && s.in_flight && !s.acked && !s.retries && !s.tim_beacons);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    softap_quality_tx(ap, &old, TX_HT, 2, true, now);
    assert(!softap_quality(ap, a.aid)->tx.time_us && !softap_quality(ap, a.aid)->tx_retries);
    assert(softap_quality(ap, a.aid)->association == s.association);
    softap_quality_tx(ap, &meta, TX_CCK_1, 0, true, now);
    assert(softap_quality(ap, a.aid)->tx.time_us == now);
    puts("PASS  AP quality isolates clients and ignores completions from a previous association");
#endif
    assert(softap_disconnect(ap, b.aid)); // Another AID leaving changes only the BSS epoch.
    softap_tx_complete(ap, &meta, 0, true);
    assert(softap_peer_stats(ap, a.aid, &s) && !s.in_flight && s.acked == 1);
    softap_destroy(ap);
    puts("PASS  SoftAP per-association delivery, TIM submission, PS-Poll, retries and AID reuse");
}
#endif

#ifdef CONFIG_CEDARMAC_AP_UAPSD
static void trigger(softap_t *ap, station_t *s, uint8_t tid, unsigned seq, bool retry, int64_t now)
{
    uint8_t *end = dot11_start(s, uplink, FC_QOS_NULL,
                               TO_DS | POWER_MGMT | (retry ? RETRY : 0), s->bssid);
    put16(uplink + SEQUENCE, seq << 4);
    put16(end, tid);
    softap_receive(ap, uplink, dot11_end(uplink, end + 2), 0, now);
}

static unsigned nulls;

static void observe_null(const uint8_t *f, rx_phy_t phy)
{
    assert(!phy.aggregate && f[0] == FC_QOS_NULL);
    ++nulls;
}

static void uapsd_delivery(bool all)
{
    const uint8_t pmk[32] = {7, 1, 3};
    softap_config_t cfg = lab;
    cfg.pmk = pmk;
    cfg.wmm = cfg.ht20 = cfg.uapsd = true;
    softap_t *ap = softap_create(&cfg);
    station_t s;
    uint8_t mask = all ? WMM_UAPSD_ALL : WMM_UAPSD_VO | WMM_UAPSD_VI;
    join_at(ap, &s, phone, 1000, pmk, HT_PEER, TX_CCK_1, AP_UAPSD | (mask << UAPSD_SHIFT));
    handshake(ap, &s, true);
    size_t n = sta_null_data(&s, uplink, true);
    softap_receive(ap, uplink, n, 0, 7000);
    queue_ip(ap, &s, 6);
    queue_ip(ap, &s, 5);
    queue_ip(ap, &s, 6);
    assert(!next(ap, 8000));
    int64_t now = SOFTAP_BEACON_US;
    n = next(ap, now);
    assert(n && sta_receive(&s, downlink, n, now / 1000) == STA_IDLE && tim.unicast == all);
    if (!all) {
        trigger(ap, &s, 0, 1, false, now);
        assert(!next(ap, now));
        queue_ip(ap, &s, 0);
        now += SOFTAP_BEACON_US;
        n = next(ap, now);
        assert(n && sta_receive(&s, downlink, n, now / 1000) == STA_IDLE && tim.unicast);
    }
    n = sta_trigger(&s, uplink);
    assert(n == QOS_HEADER + STA_FCS && uplink[0] == FC_QOS_NULL);
    assert(le16(uplink + HEADER) == 6 && uplink[1] == (TO_DS | POWER_MGMT));
    put16(uplink + SEQUENCE, 2 << 4);
    softap_receive(ap, uplink, n, 0, now);
    for (int i = 0; i < 2; ++i) {
        n = next(ap, now);
        assert(n && downlink[0] == FC_QOS_DATA && (downlink[1] & PROTECTED));
        assert(downlink[HEADER] == (6 | (i ? WMM_EOSP : 0)) && (downlink[1] & MORE_DATA));
        assert(sta_receive(&s, downlink, n, now / 1000) == STA_DATA && delivered.len == 64);
        free(delivered.bytes);
        delivered = (sta_ethernet_t){0};
    }
    assert(!next(ap, now));
    trigger(ap, &s, 6, 2, true, now);
    assert(!next(ap, now)); // Retried trigger cannot start a new service period.
    uint8_t poll[20] = {0xa4};
    memcpy(poll + RA, lab.mac, 6);
    memcpy(poll + TA, s.mac, 6);
    put16(poll + 2, 0xc000 | s.aid);
    softap_receive(ap, poll, sizeof(poll), 0, now);
    n = next(ap, now);
    assert(n && downlink[0] == (all ? FC_NULL : FC_QOS_DATA) && !(downlink[1] & MORE_DATA));
    if (!all) {
        assert(!downlink[HEADER]);
    }
    assert(!next(ap, now));
    trigger(ap, &s, 4, 3, false, now);
    n = next(ap, now);
    assert(n && downlink[HEADER] == (5 | WMM_EOSP) && !(downlink[1] & MORE_DATA));
    assert(!next(ap, now));
    trigger(ap, &s, 7, 4, false, now);
    assert(next(ap, now) == QOS_HEADER + STA_FCS && downlink[0] == FC_QOS_NULL);
    assert(downlink[1] == FROM_DS && le16(downlink + HEADER) == (7 | WMM_EOSP));
    s.observe = observe_null;
    nulls = 0;
    n = QOS_HEADER + STA_FCS;
    downlink[TA] ^= 2;
    assert(sta_receive(&s, downlink, n, now / 1000) == STA_IDLE && !nulls);
    downlink[TA] ^= 2;
    assert(sta_receive(&s, downlink, n - 1, now / 1000) == STA_IDLE && !nulls);
    assert(sta_receive(&s, downlink, n, now / 1000) == STA_IDLE && nulls == 1);
    s.observe = NULL;
    assert(!next(ap, now));
    cedarmac_ap_stats_t stats;
    assert(softap_peer_stats(ap, s.aid, &stats) && stats.uapsd == mask && !stats.depth);
    assert(stats.uapsd_triggers == 3 && stats.uapsd_releases == 3 && stats.uapsd_nulls == 1);
    assert(stats.poll_releases == !all && stats.asleep);
    queue_ip(ap, &s, 5);
    n = sta_null_data(&s, uplink, false);
    softap_receive(ap, uplink, n, 0, now + 1);
    assert(next(ap, now + 2) && downlink[HEADER] == 5 && !next(ap, now + 3));
    sta_deinit(&s);
    softap_destroy(ap);
    personal_poll();
}

static void uapsd_negotiation(void)
{
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = true;
    uint8_t bits[] = {8, 4, 4, 8, 2, 2, 1, 1};
    for (unsigned tid = 0; tid < 8; ++tid) {
        assert(wmm_uapsd_bit(tid) == bits[tid] && !wmm_uapsd_bit(tid + 8));
    }
    for (unsigned mask = 0; mask <= WMM_UAPSD_ALL; ++mask) {
        if (mask) {
            assert(wmm_uapsd_bit(wmm_trigger_tid(mask)) & mask);
        }
        for (unsigned enabled = 0; enabled < 2; ++enabled) {
            cfg.uapsd = enabled;
            softap_t *ap = softap_create(&cfg);
            station_t s;
            unsigned flags = (enabled ? AP_UAPSD : 0) | (mask << UAPSD_SHIFT);
            join_at(ap, &s, phone, 1000, NULL, HT_PEER, TX_CCK_1, flags);
            unsigned negotiated = enabled ? mask : 0;
            assert(s.ht.uapsd == negotiated);
            assert(!!sta_trigger(&s, uplink) == !!negotiated);
            uint8_t info[HT_REQUEST_LEN];
            assert(ht_request(info, &s.ht) == sizeof(info));
            assert(info[sizeof(info) - 1] == (negotiated ? WMM_SP_TWO | negotiated : 0));
            sta_deinit(&s);
            softap_destroy(ap);
        }
    }
    puts("PASS  WMM U-APSD negotiates all 16 AC masks and falls back on legacy APs");
}
#endif

static void multimedia(void)
{
    static const wmm_ac_t priority[] = {
        WMM_BEST_EFFORT, WMM_BACKGROUND, WMM_BACKGROUND, WMM_BEST_EFFORT,
        WMM_VIDEO, WMM_VIDEO, WMM_VOICE, WMM_VOICE,
    };
    for (unsigned tid = 0; tid < 8; ++tid) {
        uint8_t pkt[54] = {[12] = 8, [14] = 0x45, [15] = (tid << 5) | 31};
        assert(wmm_class(tid) == priority[tid]);
        assert(wmm_tid(pkt, 34) == tid && wmm_tid(pkt, 33) == 0);
        pkt[12] = 0x86;
        pkt[13] = 0xdd;
        pkt[14] = 0x60 | (tid << 1);
        assert(wmm_tid(pkt, 54) == tid && !wmm_tid(pkt, 53));
        pkt[12] = 0x81;
        pkt[13] = 0;
        pkt[14] = tid << 5;
        assert(wmm_tid(pkt, 18) == tid && !wmm_tid(pkt, 17));
    }
    softap_config_t cfg = lab;
    cfg.wmm = true;
    softap_t *ap = softap_create(&cfg);
    station_t a, b, legacy;
    size_t n = next(ap, 0);
    assert(parameters(n, HEADER + 12, false));
    join_as(ap, &a, phone, 1000, NULL, WMM_PEER);
    join_as(ap, &b, (const uint8_t[]){2, 8, 7, 4, 5, 6}, 2000, NULL, WMM_PEER);
    join(ap, &legacy, (const uint8_t[]){2, 9, 8, 3, 2, 1}, 3000, NULL);
    for (int i = 0; i < 4; ++i) {
        queue_ip(ap, &a, (uint8_t[]){1, 0, 6, 4}[i]);
    }
    for (int i = 0; i < 4; ++i) {
        assert(next(ap, 4000) && downlink[0] == FC_QOS_DATA && !le16(downlink + SEQUENCE));
        assert(le16(downlink + HEADER) == ((uint8_t[]){6, 4, 0, 1})[i]);
        assert(!!(downlink[1] & 0x20) == (i != 3));
    }
    queue_ip(ap, &b, 6);
    assert(next(ap, 5000) && !le16(downlink + SEQUENCE)); // B's own TID 6 sequence
    queue_ip(ap, &a, 2);
    for (unsigned i = 1; i <= 3; ++i) {
        queue_ip(ap, &a, 6);
        assert(next(ap, 5100) && downlink[24] == 6 && le16(downlink + SEQUENCE) == i * 16);
    }
    queue_ip(ap, &a, 6);
    assert(next(ap, 5200) && downlink[24] == 2); // Bound starvation.
    assert(next(ap, 5300) && downlink[24] == 6);
    queue_ip(ap, &legacy, 7);
    assert(next(ap, 5400) && downlink[0] == FC_DATA);
    softap_destroy(ap);
    puts("PASS  SoftAP WMM negotiation, all priorities, per-recipient sequences and bounded service");

    const uint8_t pmk[32] = {2, 4, 6};
    cfg.pmk = pmk;
    ap = softap_create(&cfg);
    join_as(ap, &a, phone, 1000, pmk, WMM_PEER);
    handshake(ap, &a, true);
    exchange(ap, &a, 7000);
    queue_ip(ap, &a, 6);
    n = next(ap, 8000);
    assert(n && downlink[0] == FC_QOS_DATA && downlink[24] == 6 && (downlink[1] & PROTECTED));
    downlink[24] ^= 1;
    assert(sta_receive(&a, downlink, n, 8) == STA_IDLE && !delivered.bytes);
    downlink[24] ^= 1;
    assert(sta_receive(&a, downlink, n, 8) == STA_DATA && delivered.len == 64);
    free(delivered.bytes);
    delivered = (sta_ethernet_t){0};
    assert(sta_receive(&a, downlink, n, 8) == STA_IDLE && !delivered.bytes);
    sta_deinit(&a);
    softap_destroy(ap);
    personal_poll();
    puts("PASS  SoftAP WMM full MTU, protected QoS TID integrity, replay and legacy group data");
}

static unsigned subframes;

static void count_subframes(sta_ethernet_t p)
{
    assert(p.len == 15 && same(p.bytes, lab.mac) && same(p.bytes + 6, phone));
    assert(p.bytes[12] == 8 && p.bytes[13] == 0 && p.bytes[14] == subframes);
    ++subframes;
    free(p.bytes);
}

static void ht_aggregate(void)
{
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = true;
    cfg.deliver = count_subframes;
    softap_t *ap = softap_create(&cfg);
    station_t s;
    join_as(ap, &s, phone, 1000, NULL, HT_PEER);
    uint8_t *p = dot11_start(&s, uplink, FC_QOS_DATA, TO_DS, lab.mac);
    uplink[24] = 0x80;
    for (unsigned i = 0; i < 2; ++i) {
        memcpy(p, lab.mac, 6);
        memcpy(p + 6, phone, 6);
        memcpy(p + 12, (uint8_t[]){0, 9, 0xaa, 0xaa, 3, 0, 0, 0, 8, 0, i, 0}, 12);
        p += i ? 23 : 24;
    }
    size_t n = dot11_end(uplink, p);
    p[-12] ^= 1; // Second source does not belong to this client.
    assert(!softap_receive(ap, uplink, n, 0, 2000) && !subframes);
    p[-12] ^= 1;
    assert(!softap_receive(ap, uplink, n - 1, 0, 2000) && !subframes);
    assert(softap_receive(ap, uplink, n, 0, 2000) == s.aid && subframes == 2);
    uplink[1] |= RETRY;
    assert(!softap_receive(ap, uplink, n, 0, 2100) && subframes == 2);
    softap_destroy(ap);
    puts("PASS  SoftAP HT20 A-MSDU source isolation, whole-frame validation and duplicate handling");
}

static void client_packet(softap_t *ap, station_t *from, station_t *to,
                          const uint8_t *dest, bool relay, int64_t now)
{
    uint8_t eth[64] = {[12] = 8, [13] = 6};
    memcpy(eth, dest, 6);
    memcpy(eth + 6, from->mac, 6);
    size_t n = sta_encapsulate(from, eth, sizeof(eth), uplink);
    assert(n && !delivered.bytes);
    assert(softap_receive(ap, uplink, n, 0, now) == ((relay || (dest[0] & 1)) ? from->aid : 0));
    if (dest[0] & 1) {
        check_packet(eth, sizeof(eth));
    }
    assert(!delivered.bytes);
    uplink[1] |= RETRY;
    assert(!softap_receive(ap, uplink, n, 0, now) && !delivered.bytes);
    n = next(ap, now);
    if (relay) {
        assert(n && same(downlink + RA, dest) && same(downlink + TA, lab.mac));
        assert(same(downlink + ADDR3, from->mac) && !!(downlink[1] & PROTECTED) == !!to->security);
        assert(sta_receive(to, downlink, n, now / 1000) == STA_DATA);
        check_packet(eth, sizeof(eth));
        assert(!next(ap, now));
    } else {
        assert(!n);
    }
}

static void mixed_destinations(softap_t *ap, station_t *a, station_t *b, bool relay)
{
    uint8_t *p = dot11_start(a, uplink, FC_QOS_DATA, TO_DS, lab.mac);
    uplink[HEADER] = 0x80;
    for (int i = 0; i < 2; ++i) {
        memcpy(p, i ? b->mac : lab.mac, 6);
        memcpy(p + 6, a->mac, 6);
        memcpy(p + 12, (uint8_t[]){0, 9, 0xaa, 0xaa, 3, 0, 0, 0, 8, 0, i, 0}, 12);
        p += i ? 23 : 24;
    }
    size_t len = dot11_end(uplink, p);
    p[-12] ^= 1;
    assert(!softap_receive(ap, uplink, len, 0, 7000) && !delivered.bytes);
    p[-12] ^= 1;
    assert(!softap_receive(ap, uplink, len - 1, 0, 7000) && !delivered.bytes);
    assert(!next(ap, 7000));
    if (!relay) {
        assert(!softap_receive(ap, uplink, len, 0, 7000));
        assert(!delivered.bytes && !next(ap, 7000));
        // A group subframe is for the AP alone, even within an A-MSDU.
        memset(uplink + QOS_HEADER, 0xff, 6);
        size_t one = QOS_HEADER + 23 + STA_FCS;
        assert(softap_receive(ap, uplink, one, 0, 7100) == a->aid);
        assert(delivered.len == 15 && is_broadcast(delivered.bytes) && !next(ap, 7100));
        free(delivered.bytes);
        delivered = (sta_ethernet_t){0};
        uint8_t multicast[] = {1, 0, 94, 0, 0, 1};
        memcpy(uplink + QOS_HEADER, multicast, 6);
        assert(softap_receive(ap, uplink, one, 0, 7200) == a->aid);
        assert(delivered.len == 15 && same(delivered.bytes, multicast) && !next(ap, 7200));
        free(delivered.bytes);
        delivered = (sta_ethernet_t){0};
        return;
    }
    assert(softap_receive(ap, uplink, len, 0, 7000) == a->aid);
    uint8_t eth[15] = {[12] = 8};
    memcpy(eth, lab.mac, 6);
    memcpy(eth + 6, a->mac, 6);
    check_packet(eth, sizeof(eth));
    len = next(ap, 7000);
    assert(len && sta_receive(b, downlink, len, 7) == STA_DATA);
    memcpy(eth, b->mac, 6);
    eth[14] = 1;
    check_packet(eth, sizeof(eth));
    assert(!next(ap, 7000));
}

static void isolation(bool relay, bool secure)
{
    const uint8_t key[32] = {1, 6, 7}, other[] = {2, 1, 2, 3, 4, 6};
    const uint8_t group[] = {1, 0, 94, 0, 0, 1}, all[] = {255, 255, 255, 255, 255, 255};
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = true;
    cfg.pmk = secure ? key : NULL;
#ifdef CONFIG_CEDARMAC_AP_RELAY
    cfg.relay = relay;
#endif
    softap_t *ap = softap_create(&cfg);
    station_t a, b;
    join_as(ap, &a, phone, 1000, cfg.pmk, HT_PEER);
    if (secure) {
        handshake_at(ap, &a, true, 2000);
    }
    join_as(ap, &b, other, 3000, cfg.pmk, HT_PEER);
    if (secure) {
        handshake_at(ap, &b, true, 4000);
    }
    exchange(ap, &a, 5000);
    exchange(ap, &b, 5500);
    client_packet(ap, &a, &b, b.mac, relay, 6000);
    client_packet(ap, &b, &a, a.mac, relay, 6100);
    client_packet(ap, &a, &b, group, relay, 6200);
    client_packet(ap, &a, &b, all, relay, 6300);
    client_packet(ap, &a, &b, a.mac, false, 6400);
    if (!secure) {
        mixed_destinations(ap, &a, &b, relay);
        // A departing sender cannot leave traffic for a sleeping receiver.
        size_t n = sta_null_data(&b, uplink, true);
        softap_receive(ap, uplink, n, 0, 8000);
        uint8_t eth[64] = {[12] = 8};
        memcpy(eth, b.mac, 6);
        memcpy(eth + 6, a.mac, 6);
        assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_DROPPED);
        n = sta_encapsulate(&a, eth, sizeof(eth), uplink);
        assert(n && softap_receive(ap, uplink, n, 0, 8000) == (relay ? a.aid : 0));
        assert(!next(ap, 8000) && softap_disconnect(ap, a.aid));
#ifdef CONFIG_CEDARMAC_AP_STATS
        cedarmac_ap_stats_t stats;
        assert(softap_peer_stats(ap, b.aid, &stats) && !stats.depth && stats.source_left == relay);
#endif
        assert(next(ap, 8000) && downlink[0] == FC_DEAUTH);
        n = sta_null_data(&b, uplink, false);
        softap_receive(ap, uplink, n, 0, 8100);
        assert(!next(ap, 8100));
        join_as(ap, &a, phone, 9000, NULL, HT_PEER);
        exchange(ap, &a, 10000);
        client_packet(ap, &a, &b, b.mac, relay, 10100);
        client_packet(ap, &b, &a, all, relay, 10200);
        n = sta_null_data(&b, uplink, true);
        softap_receive(ap, uplink, n, 0, 10300);
        n = sta_encapsulate(&a, eth, sizeof(eth), uplink);
        assert(n && softap_receive(ap, uplink, n, 0, 10300) == (relay ? a.aid : 0));
        unsigned old = b.aid;
        assert(softap_disconnect(ap, old));
        assert(next(ap, 10400) && downlink[0] == FC_DEAUTH);
        join_as(ap, &b, (uint8_t[]){2, 5, 6, 7, 8, 9}, 10500, NULL, HT_PEER);
        assert(b.aid == old && !next(ap, 10600));
        client_packet(ap, &a, &b, b.mac, relay, 10700);
    }
    sta_deinit(&a);
    sta_deinit(&b);
    softap_destroy(ap);
    printf("PASS  SoftAP %s client policy with %s\n", relay ? "forwarding" : "isolated",
           secure ? "WPA2 and receiver keys" : "group delivery, A-MSDU and reconnect");
}

#ifdef CONFIG_CEDARMAC_AP_MULTICAST_UNICAST
static void multicast_copy(softap_t *ap, station_t *peer, const uint8_t *eth, int64_t now)
{
    size_t n = next(ap, now);
    assert(n && meta.aid == peer->aid && same(downlink + RA, peer->mac));
    assert(downlink[0] == FC_QOS_DATA && (downlink[1] & PROTECTED));
    assert(sta_receive(peer, downlink, n, now / 1000) == STA_DATA);
    uint8_t expected[64];
    memcpy(expected, eth, sizeof(expected));
    memcpy(expected, peer->mac, 6);
    check_packet(expected, sizeof(expected));
}

static void multicast_clients(bool relay)
{
    const uint8_t key[32] = {1, 6, 7}, second[] = {2, 6, 7, 8, 9, 10};
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = true;
    cfg.pmk = key;
#ifdef CONFIG_CEDARMAC_AP_RELAY
    cfg.relay = relay;
#endif
    softap_t *ap = softap_create(&cfg);
    station_t a, b;
    uint8_t v4[64] = {1, 0, 94, 2, 3, 4, [12] = 8, [14] = 0x45, [17] = 50,
                      [30] = 239, 130, 3, 4};
    uint8_t v6[64] = {0x33, 0x33, 1, 2, 3, 4, [12] = 0x86, 0xdd, 0x60,
                      [19] = 10, [38] = 0xff, 2, [50] = 1, 2, 3, 4};
    memcpy(v4 + 6, lab.mac, 6);
    memcpy(v6 + 6, lab.mac, 6);
    assert(softap_ethernet(ap, v4, sizeof(v4)) == SOFTAP_TX_DROPPED);
    join_as(ap, &a, phone, 1000, key, HT_PEER);
    handshake_at(ap, &a, true, 2000);
    join_as(ap, &b, second, 3000, key, HT_PEER);
    handshake_at(ap, &b, true, 4000);
    assert(softap_ethernet(ap, v4, sizeof(v4)) == SOFTAP_TX_QUEUED);
    multicast_copy(ap, &a, v4, 5000);
    multicast_copy(ap, &b, v4, 5100);
    assert(!next(ap, 5200));

    // The AP still sees the original destination. Forward only to b,
    // never back to a or across the isolation boundary.
    memcpy(v4 + 6, a.mac, 6);
    size_t n = sta_encapsulate(&a, v4, sizeof(v4), uplink);
    assert(n && softap_receive(ap, uplink, n, 0, 5300) == a.aid);
    check_packet(v4, sizeof(v4));
    if (relay) {
        multicast_copy(ap, &b, v4, 5400);
    }
    assert(!next(ap, 5500));

    // A sleeping client gets an individual TIM bit. Other recipients
    // continue to receive traffic even once the sleep queue is full.
    n = sta_null_data(&a, uplink, true);
    assert(n);
    softap_receive(ap, uplink, n, 0, 5600);
    for (int i = 0; i < 5; ++i) {
        v6[63] = i;
        assert(softap_ethernet(ap, v6, sizeof(v6)) == SOFTAP_TX_QUEUED);
        multicast_copy(ap, &b, v6, 5700 + i * 2);
        assert(!next(ap, 5701 + i * 2));
    }
#ifdef CONFIG_CEDARMAC_AP_STATS
    cedarmac_ap_stats_t stats;
    assert(softap_peer_stats(ap, a.aid, &stats) && stats.depth == 4 &&
           stats.buffered == 4 && stats.dropped_full == 1 && !stats.deferred);
#endif
    int64_t now = SOFTAP_BEACON_US;
    n = next(ap, now);
    assert(n && sta_receive(&a, downlink, n, now / 1000) == STA_IDLE);
    assert(tim.unicast && !tim.group && meta.tim == (1u << a.aid));
    n = sta_null_data(&a, uplink, false);
    softap_receive(ap, uplink, n, 0, ++now);
    for (int i = 0; i < 4; ++i) {
        v6[63] = i;
        multicast_copy(ap, &a, v6, ++now);
    }
    assert(!next(ap, ++now));
    // A mismatched multicast mapping stays on the group path.
    v6[5]++;
    assert(softap_ethernet(ap, v6, sizeof(v6)) == SOFTAP_TX_QUEUED);
    assert(next(ap, ++now) && !meta.aid && same(downlink + RA, v6) && !next(ap, ++now));
    sta_deinit(&a);
    sta_deinit(&b);
    softap_destroy(ap);
    puts("PASS  Protected per-client IPv4/IPv6 multicast, source exclusion, TIM and bounded queues");
}
#endif

static void ht40_clients(void)
{
    const unsigned all = 0x3ffe;
    for (unsigned primary = 1; primary <= 13; ++primary) {
        uint16_t channel = 1u << primary;
        assert(ht_secondary(primary, all) == (primary <= 7 ? 1 : 3));
        assert(!ht_secondary(primary, channel));
        assert(!ht_secondary(primary, all ^ channel));
        if (primary <= 9) {
            assert(ht_secondary(primary, channel | (channel << 4)) == 1);
        }
        if (primary >= 5) {
            assert(ht_secondary(primary, channel | (channel >> 4)) == 3);
        }
    }
    assert(!ht_secondary(0, 0xffff) && !ht_secondary(14, 0xffff));
    softap_config_t cfg = lab;
    cfg.secondary = 1;
    assert(!softap_create(&cfg));
    cfg.wmm = cfg.ht20 = true;
    cfg.channels = 1u << lab.channel;
    assert(!softap_create(&cfg));
    cfg.channels = STA_DEFAULT_CHANNELS;
    softap_t *ap = softap_create(&cfg);
    assert(ap && softap_secondary(ap) == 1 && !softap_switch_due(ap, 1, 3, 0));
    station_t a, b;
    join_as(ap, &a, phone, 1000, NULL, HT_PEER);
    assert(a.ht.secondary == 1 && a.ht.short40 && a.ht.short20);
    join_at(ap, &b, (uint8_t[]){2, 7, 6, 5, 4, 3}, 2000, NULL, HT_PEER, TX_CCK_1, FORCE_HT20);
    assert(b.ht.mcs && !b.ht.secondary && b.ht.short20);
    queue_ip(ap, &a, 0);
    assert(next(ap, 3000) && meta.wide && meta.aid == a.aid);
    queue_ip(ap, &b, 0);
    assert(next(ap, 4000) && !meta.wide && meta.aid == b.aid);
    size_t n = next(ap, SOFTAP_BEACON_US);
    assert(n && downlink[0] == FC_BEACON && !meta.wide);
    ie_reader_t r = {downlink + 36, n - 36 - STA_FCS};
    const uint8_t *ie;
    while ((ie = ie_next(&r)) && ie[0] != 61) {}
    assert(ie && ie[2] == lab.channel && ie[3] == 5 && (ie[4] & 3) == 2);
    uint8_t *body = dot11_start(&b, uplink, FC_ACTION, 0, b.bssid);
    memcpy(body, (uint8_t[]){4, 0, 72, 1, 1}, 5);
    n = dot11_end(uplink, body + 5);
    softap_receive(ap, uplink, n, 0, 103000);
    assert(softap_secondary(ap) == 1);
    body[4] = 4;
    softap_receive(ap, uplink, n, 0, 104000);
    assert(!softap_secondary(ap));
    queue_ip(ap, &a, 0);
    assert(next(ap, 105000) && !meta.wide && meta.aid == a.aid);
    n = next(ap, 2 * SOFTAP_BEACON_US);
    assert(n && !ht_parse(downlink + 36, n - 36 - STA_FCS, lab.channel).secondary);
    sta_deinit(&a);
    sta_deinit(&b);
    softap_destroy(ap);

    ap = softap_create(&cfg);
    assert(ap);
    join_at(ap, &a, phone, 1000, NULL, HT_PEER, TX_CCK_1, INTOLERANT);
    assert(!softap_secondary(ap) && a.ht.mcs && !a.ht.secondary);
    sta_deinit(&a);
    softap_destroy(ap);

    cfg.channel = 11;
    cfg.secondary = 3;
    ap = softap_create(&cfg);
    assert(ap && softap_secondary(ap) == 3);
    n = next(ap, SOFTAP_BEACON_US);
    assert(n && ht_parse(downlink + 36, n - 36 - STA_FCS, cfg.channel).secondary == 3);
    softap_destroy(ap);
    puts("PASS  SoftAP selects a permitted secondary and serves both HT20 and HT40 clients");
}

static void ht_clients(void)
{
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = true;
    softap_t *ap = softap_create(&cfg);
    station_t a, b, legacy;
    join_as(ap, &a, phone, 1000, NULL, HT_PEER);
    assert(a.ht.mcs == 255 && !a.ht.secondary && a.ht.short20 && !a.ht.short40);
    join_as(ap, &b, (const uint8_t[]){2, 6, 5, 4, 8, 7}, 2000, NULL, HT_LONG_GI);
    assert(b.ht.mcs == 255 && !b.ht.short20);
    join(ap, &legacy, (const uint8_t[]){2, 6, 5, 4, 8, 9}, 3000, NULL);
    exchange(ap, &a, 4000);
    exchange(ap, &b, 5000);
    exchange(ap, &legacy, 6000);
    for (int i = 0; i < 32; ++i) {
        queue_ip(ap, &a, 3);
        assert(next(ap, 7000) && meta.rates.rate[0] == 0x1b && meta.rates.rate[1] == 0x11);
        softap_tx_complete(ap, &meta, 0, true);
        if (i < 2) {
            queue_ip(ap, &b, 0);
            assert(next(ap, 7000) && meta.rates.rate[0] == 0x13);
            softap_tx_complete(ap, &meta, 4, false);
        }
    }
    queue_ip(ap, &a, 0);
    assert(next(ap, 8000) && meta.rates.rate[0] == 0x1c);
    queue_ip(ap, &b, 0);
    assert(next(ap, 8000) && meta.rates.rate[0] == 0x12);
    unicast_rate(ap, &legacy, 48);
    assert(sta_start_tx_ba(&a, 0, 12, 9));
    softap_receive(ap, uplink, up, 0, 9000);
    up = 0;
    size_t n = next(ap, 9100);
    assert(n && downlink[0] == FC_ACTION && le16(downlink + 27) == 37);
    assert(sta_receive(&a, downlink, n, 10) == STA_IDLE && a.tx_ba[0].state != BA_WAIT);
    n = next(ap, SOFTAP_BEACON_US);
    assert(n && downlink[0] == FC_BEACON);
    ie_reader_t r = {downlink + 36, n - 36 - STA_FCS};
    const uint8_t *ie;
    while ((ie = ie_next(&r)) && ie[0] != 61) {}
    assert(ie && ie[1] == 22 && ie[2] == lab.channel && !ie[3] && (ie[4] & 3) == 3);
    assert(sta_receive(&a, downlink, n, 103) == STA_IDLE && a.ht.mcs && a.phase == STA_ASSOCIATED);
    softap_destroy(ap);
    puts("PASS  SoftAP mixed HT20 and legacy clients, separate MCS and guard intervals, ADDBA decline");

    const uint8_t pmk[32] = {5, 4, 3, 2, 1};
    cfg.pmk = pmk;
    ap = softap_create(&cfg);
    join_as(ap, &a, phone, 1000, pmk, HT_PEER);
    handshake(ap, &a, true);
    assert(a.ht.mcs && a.ht.short20);
    exchange(ap, &a, 7000);
    sta_deinit(&a);
    softap_destroy(ap);
    personal_poll();
    puts("PASS  SoftAP WPA2 HT20 full-MTU protected QoS on uplink and downlink");
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    cfg.hidden = true;
    ap = softap_create(&cfg);
    assert(ap);
    join_at(ap, &a, phone, 1000, pmk, HT_PEER, TX_CCK_1, USE_SCAN);
    handshake(ap, &a, true);
    assert(a.ht.mcs && a.ht.short20 && a.joined_by_probe);
    exchange(ap, &a, 7000);
    sta_deinit(&a);
    softap_destroy(ap);
    personal_poll();
    puts("PASS  Direct hidden-AP join completes WPA2 and protected HT20 traffic after freeing the result");
#endif
}

static void leave(softap_t *ap, station_t *s, int64_t us)
{
    uint8_t *body = dot11_start(s, uplink, FC_DISASSOC, 0, s->bssid);
    put16(body, 8);
    size_t n = HEADER + 2;
    if (personal_uses_pmf(s->security)) {
        n = personal_protect_mgmt(s->security, uplink, n, sizeof(uplink) - STA_FCS);
        assert(n == HEADER + 18 && (uplink[1] & PROTECTED));
    }
    softap_receive(ap, uplink, dot11_end(uplink, uplink + n), 0, us);
}

#if defined(CONFIG_CEDARMAC_AP_RX_AMPDU) || defined(CONFIG_CEDARMAC_AP_TX_AMPDU)
static struct {
    uint8_t peer[6], tid;
    bool active;
} ba_slots[WMAC_AP_BA_SLOTS];
static unsigned ba_set, ba_clear;

static bool ba_configure(unsigned slot, const uint8_t *peer, uint8_t tid, uint16_t start)
{
    assert(slot < WMAC_AP_BA_SLOTS && tid < 8 && start <= 4095);
    if (peer) {
        assert(!ba_slots[slot].active);
        memcpy(ba_slots[slot].peer, peer, 6);
        ba_slots[slot].tid = tid;
        ++ba_set;
    } else {
        assert(ba_slots[slot].active && ba_slots[slot].tid == tid);
        ++ba_clear;
    }
    ba_slots[slot].active = peer != NULL;
    return true;
}

#endif

#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
static unsigned ba_delivered, ba_observed;

static uint16_t ba_request(softap_t *ap, station_t *s, unsigned tid, uint16_t timeout, int64_t now)
{
    uint8_t *p = dot11_start(s, uplink, FC_ACTION, 0, s->bssid);
    p[0] = 3;
    p[1] = 0;
    p[2] = 7;
    put16(p + 3, (64 << 6) | (tid << 2) | 2);
    put16(p + 5, timeout);
    put16(p + 7, 123 << 4);
    softap_receive(ap, uplink, dot11_end(uplink, p + 9), 0, now);
    assert(next(ap, now) && downlink[0] == FC_ACTION && same(downlink + RA, s->mac));
    assert(downlink[24] == 3 && downlink[25] == 1 && downlink[26] == 7);
    if (!le16(downlink + 27)) {
        assert(le16(downlink + 29) == ((RX_WINDOW << 6) | (tid << 2) | 2));
        assert(le16(downlink + 31) == timeout);
    }
    return le16(downlink + 27);
}

static void ba_clients(void)
{
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = true;
    cfg.configure_ba = ba_configure;
    softap_t *ap = softap_create(&cfg);
    station_t a, b;
    join_as(ap, &a, phone, 1000, NULL, HT_PEER);
    join_as(ap, &b, (uint8_t[]){2, 7, 3, 8, 1, 8}, 2000, NULL, HT_PEER);
    assert(!ba_request(ap, &a, 0, 0, 4000));
    assert(!ba_request(ap, &b, 0, 0, 5000));
    assert(!ba_request(ap, &a, 5, 10, 6000));
    cedarmac_ap_stats_t stats;
    assert(softap_peer_stats(ap, a.aid, &stats) && stats.rx_ba_active == 0x21);
    assert(softap_peer_stats(ap, b.aid, &stats) && stats.rx_ba_active == 1 && !stats.rx_ampdu);
    assert(ba_set == 3 && !ba_clear && same(ba_slots[0].peer, a.mac));
    assert(same(ba_slots[1].peer, b.mac) && same(ba_slots[2].peer, a.mac));
    assert(ba_request(ap, &b, 5, 0, 7000) == 37);
    softap_tick(ap, 16000);
    assert(!ba_clear);
    softap_tick(ap, 17000);
    assert(ba_clear == 1 && !ba_slots[2].active);
    assert(next(ap, 18000) && downlink[0] == FC_ACTION && same(downlink + RA, a.mac));
    assert(downlink[25] == 2 && le16(downlink + 26) == 5 << 12 && le16(downlink + 28) == 39);
    assert(!ba_request(ap, &b, 5, 0, 19000));
    leave(ap, &a, 20000);
    assert(ba_clear == 2 && !ba_slots[0].active && ba_slots[1].active && ba_slots[2].active);
    assert(!ba_request(ap, &b, 5, 0, 21000) && ba_set == 4);
    softap_destroy(ap);
    assert(ba_set == ba_clear);
    sta_deinit(&a);
    sta_deinit(&b);
    puts("PASS  Three AP RX agreements track clients and TIDs across retry, expiry and departure");
}

static void ba_delivery(sta_ethernet_t packet)
{
    assert(packet.len == 64 && packet.bytes[14] == ba_delivered);
    ++ba_delivered;
    free(packet.bytes);
}

static void ba_observe(unsigned aid, const rx_mpdu_t *frame)
{
    assert(aid == 1 && ba_delivered == ba_observed + 1 && frame->phy.aggregate);
    assert(frame->phy.mcs == ba_observed && same(frame->bytes + TA, phone));
    ++ba_observed;
}

static void ba_order(void)
{
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = true;
    cfg.configure_ba = ba_configure;
    cfg.deliver = ba_delivery;
    cfg.observe = ba_observe;
    cfg.pmk = (uint8_t[32]){3, 7, 1};
    cfg.pmf = CEDAR_PMF_REQUIRED;
    softap_t *ap = softap_create(&cfg);
    station_t a;
    join_as(ap, &a, phone, 1000, cfg.pmk, HT_PEER);
    handshake(ap, &a, true);
    assert(personal_uses_pmf(a.security));
    assert(sta_start_tx_ba(&a, 0, 4095, 9) && (uplink[1] & PROTECTED));
    softap_receive(ap, uplink, up, 0, 9000);
    up = 0;
    size_t n = next(ap, 9100);
    assert(n && downlink[0] == FC_ACTION && (downlink[1] & PROTECTED));
    assert(sta_receive(&a, downlink, n, 10) == STA_IDLE && a.tx_ba[0].state == BA_ACTIVE);
    uint8_t eth[64] = {[12] = 8}, frame[5][STA_MAX_TX];
    memcpy(eth, a.bssid, 6);
    memcpy(eth + 6, a.mac, 6);
    rx_phy_t phy[5];
    for (unsigned i = 0; i < 5; ++i) {
        eth[14] = i;
        n = sta_encapsulate(&a, eth, sizeof(eth), frame[i]);
        assert(n && frame[i][0] == FC_QOS_DATA && (frame[i][1] & PROTECTED));
        put16(frame[i] + SEQUENCE, ((unsigned[]){4095, 0, 2, 4, 6})[i] << 4);
        phy[i] = (rx_phy_t){.ht = true, .aggregate = true, .mcs = i};
    }
    // Receiving the next packet first leaves room for its predecessor,
    // including the predecessor's lower packet number.
    assert(!softap_receive_phy(ap, frame[1], n, 0, phy[1], 11000));
    assert(!ba_delivered);
    assert(softap_receive_phy(ap, frame[0], n, 0, phy[0], 12000) == a.aid);
    assert(ba_delivered == 2 && ba_observed == 2);
    assert(!softap_receive_phy(ap, frame[1], n, 0, phy[1], 13000));
    assert(!softap_receive_phy(ap, frame[2], n, 0, phy[2], 14000));
    softap_receive(ap, uplink, sta_null_data(&a, uplink, true), 0, 15000);
    uint8_t bar[20 + STA_FCS] = {FC_BAR};
    memcpy(bar + RA, a.bssid, 6);
    memcpy(bar + TA, a.mac, 6);
    put16(bar + 16, 4);
    put16(bar + 18, 2 << 4);
    softap_receive(ap, bar, sizeof(bar), 0, 16000);
    assert(ba_delivered == 3 && ba_observed == 3);
    cedarmac_ap_stats_t stats;
    assert(softap_peer_stats(ap, a.aid, &stats) && stats.asleep);
    assert(!softap_receive_phy(ap, frame[3], n, 0, phy[3], 18000));
    sta_stop_tx_ba(&a, 0);
    assert(up && (uplink[1] & PROTECTED));
    softap_receive(ap, uplink, up, 0, 19000);
    up = 0;
    assert(ba_delivered == 4 && ba_observed == 4 && ba_set == ba_clear);
    assert(softap_peer_stats(ap, a.aid, &stats));
    assert(!stats.rx_ba_active && stats.rx_ba_received == 1 && stats.rx_ampdu == 4);
    assert(!softap_receive_phy(ap, frame[4], n, 0, phy[4], 20000));
    sta_deinit(&a);
    softap_destroy(ap);
    personal_poll();
    puts("PASS  Protected AP aggregation, sequence wrap, BAR, sleep, ordered delivery and PMF DELBA");
}
#endif

#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
static void tx_ba_clients(void)
{
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = cfg.tx_ampdu = true;
    cfg.pmk = (const uint8_t[32]){5, 1, 2, 1};
    cfg.pmf = CEDAR_PMF_REQUIRED;
    softap_t *ap = softap_create(&cfg);
    station_t a, b;
    join_as(ap, &a, phone, 1000, cfg.pmk, HT_PEER);
    handshake(ap, &a, true);
    join_as(ap, &b, (uint8_t[]){2, 9, 8, 7, 6, 5}, 7000, cfg.pmk, HT_PEER);
    handshake_at(ap, &b, true, 9000);
    a.configure_ba = ba_configure;
    queue_ip(ap, &a, 5);
    assert(next(ap, 11000) && meta.aid == a.aid && meta.tid == 5);
    softap_tx_complete(ap, &meta, 0, true);
    size_t n = next(ap, 12000);
    assert(n && downlink[0] == FC_ACTION && (downlink[1] & PROTECTED));
    queue_ip(ap, &a, 5);
    queue_ip(ap, &b, 5);
    uint8_t request[STA_MAX_TX];
    memcpy(request, downlink, n);
    // The advertised starting sequence is reserved until the reply.
    // Another client can still use the same TID.
    assert(next(ap, 12500) && meta.aid == b.aid);
    assert(!next(ap, 13000));
    assert(sta_receive(&a, request, n, 14) == STA_IDLE && up && (uplink[1] & PROTECTED));
    softap_receive(ap, uplink, up, 0, 15000);
    up = 0;
    cedarmac_ap_stats_t stats;
    assert(softap_peer_stats(ap, a.aid, &stats) && stats.tx_ba_active == 0x20);
    assert(softap_peer_stats(ap, b.aid, &stats) && !stats.tx_ba_active);
    queue_ip(ap, &a, 5);
    n = next(ap, 16000);
    assert(n && meta.aid == a.aid && meta.key_slot == a.aid + 3);
    uint8_t member[STA_MAX_TX];
    softap_tx_t second;
    ht_link_t link;
    size_t m = softap_next_member(ap, &meta, 16000, member, &second, &link);
    assert(m && second.aid == meta.aid && second.tid == 5 && meta.key_slot == second.key_slot);
    assert(link.mcs == 255 && link.ampdu_params == 7 << 2);
    assert(le16(downlink + SEQUENCE) == 16 && le16(member + SEQUENCE) == 32);
    uint8_t ip[64] = {[12] = 8, [14] = 0x45, [15] = 5 << 5};
    memcpy(ip, a.mac, 6);
    memcpy(ip + 6, lab.mac, 6);
    assert(sta_receive(&a, downlink, n, 16) == STA_DATA);
    check_packet(ip, sizeof(ip));
    assert(sta_receive(&a, member, m, 16) == STA_DATA);
    check_packet(ip, sizeof(ip));
    softap_block_ack_result(ap, &meta, 2);
    assert(softap_peer_stats(ap, a.aid, &stats) && stats.tx_ba_acked == 2 &&
           stats.tx_ampdu == 2 && stats.tx_ba_confirmed == 0x20);
    // The next queued receiver and the next TID must retain service order.
    queue_ip(ap, &a, 5);
    queue_ip(ap, &b, 5);
    queue_ip(ap, &a, 5);
    queue_ip(ap, &a, 0);
    assert(next(ap, 17000) && meta.aid == a.aid);
    assert(!softap_next_member(ap, &meta, 17000, member, &second, &link));
    assert(next(ap, 17000) && meta.aid == b.aid);
    assert(next(ap, 17000) && meta.aid == a.aid && meta.tid == 5);
    assert(!softap_next_member(ap, &meta, 17000, member, &second, &link));
    assert(next(ap, 17000) && meta.aid == a.aid && !meta.tid);
    // A sleeping client is still entitled to just one frame per PS-Poll.
    softap_receive(ap, uplink, sta_null_data(&a, uplink, true), 0, 18000);
    queue_ip(ap, &a, 5);
    queue_ip(ap, &a, 5);
    uint8_t poll[16 + STA_FCS] = {0xa4};
    put16(poll + 2, 0xc000 | a.aid);
    memcpy(poll + RA, lab.mac, 6);
    memcpy(poll + TA, a.mac, 6);
    softap_receive(ap, poll, sizeof(poll), 0, 19000);
    assert(next(ap, 19000) && meta.aid == a.aid && (downlink[1] & 0x20));
    assert(!softap_next_member(ap, &meta, 19000, member, &second, &link));
    assert(!next(ap, 20000));
    softap_receive(ap, uplink, sta_null_data(&a, uplink, false), 0, 21000);
    assert(next(ap, 21000) && meta.aid == a.aid);
    for (unsigned i = 0; i < TX_AMPDU_STOP; ++i) {
        softap_block_ack_result(ap, &meta, 0);
    }
    n = next(ap, 22000);
    assert(n && downlink[0] == FC_ACTION && (downlink[1] & PROTECTED));
    assert(sta_receive(&a, downlink, n, 22) == STA_IDLE && !a.ba[0].window.size);
    assert(softap_peer_stats(ap, a.aid, &stats) && !stats.tx_ba_active);
    assert(ba_clear == ba_set);
    sta_deinit(&a);
    sta_deinit(&b);
    softap_destroy(ap);
    personal_poll();
    puts("PASS  SoftAP TX Block ACK, PMF, encrypted pairs, client and TID fairness, PS-Poll and fallback");
}
#endif

static void check_renewal(softap_t *ap, station_t *stay, station_t *depart, int64_t us)
{
    // The 500 ms strict GTK renewal timer uses the host's monotonic clock.
    unsigned old_slot = meta.key_slot, epoch = softap_epoch(ap);
    leave(ap, depart, us);
    assert(softap_epoch(ap) == epoch + 1);
    assert(usleep(520000) == 0);
    us += 523000;
    softap_tick(ap, us);
    assert(next(ap, us) && downlink[0] == FC_BEACON);
    size_t len = next(ap, us);
    assert(len && downlink[0] == FC_DATA && (downlink[1] & PROTECTED));
    assert(sta_receive(stay, downlink, len, us / 1000) == STA_IDLE);
    assert(up && (uplink[1] & PROTECTED));
    softap_receive(ap, uplink, up, 0, us + 1000);
    up = 0;
    softap_tick(ap, us + 2000);
    len = exchange(ap, stay, us + 3000);
    assert(meta.key_slot != old_slot);
    assert(sta_receive(depart, downlink, len, us / 1000 + 3) == STA_IDLE);
    assert(!delivered.bytes);
}

static const uint8_t lab_password[] = "station lab";

static void sae_start(station_t *s, const uint8_t mac[6], bool mismatch, cedar_pmksa_t *session, bool ft)
{
    assert(sta_init(s, mac, lab.ssid, lab.channel));
    s->ft_enabled = ft;
    s->ht_enabled = s->allow_sgi = true;
    s->deliver = delivery;
    assert(sta_secure(s, PERSONAL_WPA3, NULL, send));
    assert(personal_set_sae(s->security, CEDAR_SAE_BOTH, lab_password,
                            sizeof(lab_password) - 1 - mismatch, session));
    assert(sta_tick(s, 0) == STA_TUNE);
}

static void sae_client(softap_t *ap, station_t *s, bool h2e, bool mismatch,
                       cedar_pmksa_t *session, bool ft)
{
    sae_start(s, phone, mismatch, session, ft);
    size_t n = next(ap, 1000);
    assert(n && downlink[0] == FC_BEACON && sta_receive(s, downlink, n, 1) == STA_FOUND);
    assert(personal_uses_sae(s->security));
    softap_client_t client;
    for (unsigned seq = 1; seq <= 2; ++seq) {
        assert(sta_tick(s, seq) == STA_SEND_REQUEST);
        size_t len = sta_request(s, uplink);
        assert(len && uplink[0] == FC_AUTH && le16(uplink + HEADER) == 3);
        assert(le16(uplink + HEADER + 2) == seq);
        assert(le16(uplink + HEADER + 4) == (seq == 1 && h2e ? CEDAR_SAE_HASH : 0));
        assert(!softap_client(ap, 1, &client));
        if (seq == 1) {
            put16(uplink + HEADER + 6, 20);
            softap_receive(ap, uplink, len, 0, 1000);
            assert(next(ap, 1000) && le16(downlink + HEADER + 4) == 77);
            put16(uplink + HEADER + 6, 19);
            softap_receive(ap, uplink, len - 1, 0, 1000);
            assert(!next(ap, 1000));
        }
        softap_receive(ap, uplink, len, 0, 2000);
        n = next(ap, 2000);
        if (seq == 2 && mismatch) {
            assert(!n && !softap_client(ap, 1, &client));
            softap_tick(ap, 5003000);
            assert(!softap_client(ap, 1, &client));
            return;
        }
        assert(n == len && downlink[0] == FC_AUTH);
        assert(le16(downlink + HEADER + 2) == seq);
        uint8_t saved[STA_MAX_TX];
        memcpy(saved, downlink, n);
        uplink[1] |= RETRY;
        uplink[len - STA_FCS - 1] ^= 1;
        softap_receive(ap, uplink, len, 0, 2100);
        assert(!next(ap, 2100));
        uplink[len - STA_FCS - 1] ^= 1;
        softap_receive(ap, uplink, len, 0, 2200);
        assert(next(ap, 2200) == n && !memcmp(saved, downlink, n - STA_FCS));
        assert(sta_receive(s, downlink, n, 2) == STA_IDLE);
    }
    assert(softap_client(ap, 1, &client) && !client.online);
    assert(s->phase == STA_ASSOCIATING && sta_tick(s, 3) == STA_SEND_REQUEST);
    size_t len = sta_request(s, uplink);
    assert(len && uplink[0] == FC_ASSOC_REQ);
    softap_receive(ap, uplink, len, 0, 3000);
    n = next(ap, 3000);
    assert(n && downlink[0] == FC_ASSOC_RESP && !le16(downlink + HEADER + 2));
    assert(sta_receive(s, downlink, n, 3) == STA_HANDSHAKE);
    handshake(ap, s, true);
    assert(personal_uses_pmf(s->security) && s->ht.mcs);
    assert(softap_client(ap, s->aid, &client) && client.online && client.pmf);
    exchange(ap, s, 6000);
}

// A beacon can be due before the authentication reply.
static size_t auth_reply(softap_t *ap, int64_t us)
{
    size_t n;
    while ((n = next(ap, us)) && downlink[0] == FC_BEACON) {
    }
    assert(n && downlink[0] == FC_AUTH);
    return n;
}

static unsigned open_auth(softap_t *ap, unsigned id, int64_t us)
{
    uint8_t f[HEADER + 6 + STA_FCS] = {FC_AUTH};
    memcpy(f + RA, lab.mac, 6);
    memcpy(f + TA, (const uint8_t[]){2, 9, 9, 9, 9, id}, 6);
    memcpy(f + ADDR3, lab.mac, 6);
    put16(f + HEADER + 2, 1);
    softap_receive(ap, f, sizeof(f), 0, us);
    auth_reply(ap, us);
    assert(downlink[RA + 5] == id);
    return le16(downlink + HEADER + 4);
}

static void abandoned_joins(void)
{
    enum { REAL = 200 };
    softap_config_t cfg = lab;
    cfg.max_clients = 4;
    cfg.pmk = (uint8_t[32]){71};
    softap_t *ap = softap_create(&cfg);
    station_t s;
    join(ap, &s, phone, 1000, cfg.pmk);
    handshake(ap, &s, true);
    softap_client_t client;
    assert(softap_client(ap, s.aid, &client) && client.online);
    int64_t start = 10000;
    uint32_t epoch = softap_epoch(ap);
    for (unsigned i = 0; i < 3; ++i) {
        assert(!open_auth(ap, i, start + i));
    }
    // A join in progress keeps its slot for a while. Repeating it does not
    // extend that time, and only the oldest entry gives way.
    assert(open_auth(ap, REAL, start + 499999) == 17);
    assert(!open_auth(ap, 0, start + 499999));
    assert(!open_auth(ap, REAL, start + 500000));
    assert(open_auth(ap, 10, start + 500000) == 17);
    assert(!open_auth(ap, 1, start + 500000));
    for (unsigned i = 0; i < 100; ++i) {
        open_auth(ap, 20 + i, start + 600000 + i * 100000);
    }
    assert(softap_client(ap, s.aid, &client) && client.online && !memcmp(client.mac, phone, 6));
    assert(softap_epoch(ap) == epoch);
    while (next(ap, 12000000)) {
        assert(downlink[0] == FC_BEACON);
    }
    exchange(ap, &s, 12000000);
    sta_deinit(&s);
    softap_destroy(ap);
    puts("PASS  Abandoned joins give way to new clients without disturbing online ones");
}

static void sae_commit_from(softap_t *ap, unsigned id, bool h2e, int64_t us)
{
    const uint8_t mac[6] = {2, 9, 9, 9, 9, id};
    cedar_sae_t *sae = cedar_sae_start(mac, lab.mac, (const uint8_t *)lab.ssid, strlen(lab.ssid),
                                       (const uint8_t *)"wrong-password", 14, h2e);
    memset(uplink, 0, HEADER);
    uplink[0] = FC_AUTH;
    memcpy(uplink + RA, lab.mac, 6);
    memcpy(uplink + TA, mac, 6);
    memcpy(uplink + ADDR3, lab.mac, 6);
    size_t n = cedar_sae_write(sae, 1, uplink + HEADER, STA_MAX_TX - HEADER);
    assert(n);
    softap_receive(ap, uplink, HEADER + n + STA_FCS, 0, us);
    size_t reply = auth_reply(ap, us);
    assert(downlink[RA + 5] == id);
    if (le16(downlink + HEADER + 4) == CEDAR_SAE_TOKEN) {
        assert(cedar_sae_token(sae, downlink + HEADER + 6, reply - STA_FCS - HEADER - 6));
        n = cedar_sae_write(sae, 1, uplink + HEADER, STA_MAX_TX - HEADER);
        // A token is bound to the address it was sent to.
        ++uplink[TA + 4];
        softap_receive(ap, uplink, HEADER + n + STA_FCS, 0, us);
        auth_reply(ap, us);
        assert(le16(downlink + HEADER + 4) == CEDAR_SAE_TOKEN);
        --uplink[TA + 4];
        softap_receive(ap, uplink, HEADER + n + STA_FCS, 0, us);
        auth_reply(ap, us);
    }
    cedar_sae_destroy(sae);
}

static void sae_flood(bool h2e)
{
    softap_config_t cfg = lab;
    cfg.max_clients = 4;
    cfg.password = lab_password;
    cfg.pmf = CEDAR_PMF_REQUIRED;
    cfg.pwe = h2e ? CEDAR_SAE_H2E : CEDAR_SAE_HUNT;
    softap_t *ap = softap_create(&cfg);
    assert(ap);
    unsigned ok = h2e ? CEDAR_SAE_HASH : 0;
    for (unsigned i = 0; i < 4; ++i) {
        sae_commit_from(ap, i, h2e, 1000 + i);
        assert(le16(downlink + HEADER + 4) == ok);
    }
    sae_commit_from(ap, 4, h2e, 1900000);
    assert(le16(downlink + HEADER + 4) == 17);

    // A station answers the challenge and takes over the oldest exchange.
    station_t s;
    sae_start(&s, phone, false, NULL, false);
    int64_t us = 2100000;
    size_t n = next(ap, us);
    assert(n && downlink[0] == FC_BEACON && sta_receive(&s, downlink, n, 1) == STA_FOUND);
    const unsigned expected[] = {CEDAR_SAE_TOKEN, ok, 0};
    for (unsigned i = 0; i < 3; ++i) {
        assert(sta_tick(&s, 2 + i) == STA_SEND_REQUEST);
        n = sta_request(&s, uplink);
        softap_receive(ap, uplink, n, 0, us + i);
        n = auth_reply(ap, us + i);
        assert(le16(downlink + HEADER + 4) == expected[i]);
        assert(sta_receive(&s, downlink, n, 2 + i) == STA_IDLE);
    }
    softap_client_t client;
    assert(s.phase == STA_ASSOCIATING && softap_client(ap, 1, &client));
    assert(!memcmp(client.mac, phone, 6));
    sta_deinit(&s);
    softap_destroy(ap);
}

static void sae_floods(void)
{
    sae_flood(false);
    sae_flood(true);
    puts("PASS  SAE anti-clogging tokens and replacement of unconfirmed exchanges");
}

// Advance the hostap timer queue independently of simulated radio time.
static unsigned timer_seconds;
int __real_clock_gettime(clockid_t id, struct timespec *ts);
int __wrap_clock_gettime(clockid_t id, struct timespec *ts)
{
    int result = __real_clock_gettime(id, ts);
    if (!result && id == CLOCK_MONOTONIC) {
        ts->tv_sec += timer_seconds;
    }
    return result;
}

static void periodic_rotation(cedar_pmf_t pmf)
{
    softap_config_t cfg = lab;
    cfg.pmf = pmf;
    cfg.pmk = (uint8_t[32]){71};
    for (unsigned test = 0; test < 2; ++test) {
        cfg.gtk_rekey_interval = test ? 60 : 0;
        integrity.count = 0;
        softap_t *ap = softap_create(&cfg);
        assert(ap);
        assert(integrity.count == !!pmf);
        // The empty BSS has its own initial generation. Measure the
        // generation selected for the first client separately.
        integrity.count = 0;
        station_t s;
        join(ap, &s, phone, 1000, cfg.pmk);
        assert(integrity.count == !!pmf);
        personal_t *security = s.security;
        softap_client_t client;
        unsigned aid = s.aid;
        assert(security && s.phase == STA_SECURING && !personal_ready(security));
        assert(softap_client(ap, aid, &client) && client.associated && !client.online);
        uint8_t ip[64] = {[12] = 8};
        memcpy(ip, lab.mac, 6);
        memcpy(ip + 6, phone, 6);
        assert(!sta_encapsulate(&s, ip, sizeof(ip), uplink));
        unsigned ptks = pairwise_programs, gtks = group_programs;
        unsigned pairwise = WMAC_PAIRWISE_SLOT + aid - 1;
        assert(!wmac_ap_key_enabled(&test_mac, WMAC_AP_INTERFACE, pairwise));
        handshake(ap, &s, true);
        assert(pairwise_programs == ptks + 1 && wmac_ap_key_enabled(&test_mac, WMAC_AP_INTERFACE, pairwise));
        assert(s.security == security && personal_ready(security) && personal_has_ptk(security));
        assert(softap_client(ap, aid, &client) && client.online);
        assert(client.pmf == !!pmf && personal_uses_pmf(security) == !!pmf);
        assert(integrity.count == (pmf ? 2 : 0));
        if (pmf) {
            assert(integrity.recipient[0] != integrity.recipient[1] && integrity.slot[0] == integrity.slot[1]);
        }
        exchange(ap, &s, 6000);
        for (unsigned period = 1; period <= 2; ++period) {
            unsigned slot = meta.key_slot;
            int previous_id = pmf ? integrity.slot[0] : 0;
            integrity.count = 0;
#ifdef CONFIG_CEDARMAC_AP_STATS
            cedarmac_ap_stats_t before, after;
            assert(softap_peer_stats(ap, s.aid, &before) && before.group_generation);
#endif
            int64_t us = 7000 * period;
            timer_seconds += 58;
            softap_tick(ap, us);
            assert(!next(ap, us));
            timer_seconds += test ? 3 : 3600;
            softap_tick(ap, us);
            size_t len = next(ap, us);
            if (test) {
                assert(len && downlink[0] == FC_DATA && (downlink[1] & PROTECTED));
                assert(sta_receive(&s, downlink, len, us / 1000) == STA_IDLE);
                assert(up && (uplink[1] & PROTECTED));
                softap_receive(ap, uplink, up, 0, us + 1000);
                up = 0;
                softap_tick(ap, us + 2000);
            } else {
                assert(!len);
            }
            assert(s.security == security && personal_ready(security) && personal_has_ptk(security));
            assert(softap_client(ap, aid, &client) && client.online);
            exchange(ap, &s, us + 3000);
            assert((meta.key_slot != slot) == (test != 0));
            assert(pairwise_programs == ptks + 1 && group_programs == gtks + period * test);
            // Both endpoints install the new management key on a PMF rekey.
            assert(personal_uses_pmf(security) == !!pmf);
            assert(integrity.count == (pmf && test ? 2 : 0));
            if (pmf && test) {
                assert(integrity.recipient[0] != integrity.recipient[1]);
                assert(integrity.slot[0] == integrity.slot[1] && integrity.slot[0] != previous_id);
            }
#ifdef CONFIG_CEDARMAC_AP_STATS
            assert(softap_peer_stats(ap, s.aid, &after));
            assert(after.group_generation == before.group_generation + test);
#endif
        }
        assert(softap_disconnect(ap, aid) && !softap_client(ap, aid, &client));
        assert(!wmac_ap_key_enabled(&test_mac, WMAC_AP_INTERFACE, pairwise));
        assert(sta_link_lost(&s, 20) == STA_DISCONNECTED);
        assert(s.security == security && !personal_ready(security) && !personal_has_ptk(security));
        assert(!personal_uses_pmf(security));
        assert(!sta_encapsulate(&s, ip, sizeof(ip), uplink));
        softap_destroy(ap);
        sta_deinit(&s);
        timer_seconds = 0;
    }
    if (pmf) {
        puts("PASS  WPA2 management protection follows each group key renewal and clears on link loss");
    } else {
        puts("PASS  Configured AP group rotation repeats at 60 seconds and stays off at zero");
        puts("PASS  WPA2 data ports open after authorization, stay protected through renewal and close on link loss");
    }
}

// Restart our local AP with a different configuration, keeping the
// channel, network name and MAC. The station must renegotiate security.
static void security_change(void)
{
    const uint8_t pmk[32] = {72};
    for (unsigned secured = 0; secured < 2; ++secured) {
        softap_config_t cfg = lab;
        cfg.pmk = secured ? pmk : NULL;
        softap_t *ap = softap_create(&cfg);
        station_t s;
        assert(ap);
        join(ap, &s, phone, 1000, cfg.pmk);
        if (secured) {
            handshake(ap, &s, true);
        }
        personal_t *profile = s.security;
        assert(!!profile == secured && sta_share_channel(&s, cfg.channel));
        int64_t now = softap_next_beacon(ap);
        size_t len = next(ap, now);
        assert(len && downlink[0] == FC_BEACON && sta_receive(&s, downlink, len, now / 1000) == STA_IDLE);
        assert(s.phase == STA_ASSOCIATED && s.security == profile);
        exchange(ap, &s, now + 1000);
        now = softap_next_beacon(ap);
        softap_destroy(ap);

        cfg.pmk = secured ? NULL : pmk;
        ap = softap_create(&cfg);
        assert(ap);
        len = next(ap, now);
        assert(len && downlink[0] == FC_BEACON);
        assert(sta_receive(&s, downlink, len, now / 1000) == STA_DISCONNECTED);
        assert(s.security == profile && (!profile || !personal_has_ptk(profile)));
        assert(sta_tick(&s, s.retry_after_ms) == STA_TUNE && s.channel == cfg.channel);
        now = softap_next_beacon(ap);
        len = next(ap, now);
        assert(len && downlink[0] == FC_BEACON);
        assert(sta_receive(&s, downlink, len, now / 1000) == (secured ? STA_INCOMPATIBLE : STA_PROTECTED));
        assert(s.phase == STA_SCANNING && s.security == profile && !up);
        sta_deinit(&s);
        softap_destroy(ap);
    }
    puts("PASS  An AP security mode change ends the old association and preserves the configured station policy");
}

static unsigned advance_sec;
int __real_os_get_reltime(struct os_reltime *t);
int __wrap_os_get_reltime(struct os_reltime *t)
{
    int status = __real_os_get_reltime(t);
    t->sec += advance_sec;
    return status;
}

// A returning client uses Open System authentication, then requests
// the established SAE session in its association frame.
static unsigned resume_status(softap_t *ap, const station_t *original, const uint8_t *id,
                              bool other)
{
    station_t s = *original;
    s.mac[5] += other;
    uint8_t *body = dot11_start(&s, uplink, FC_AUTH, 0, s.bssid);
    memcpy(body, (uint8_t[]){0, 0, 1, 0, 0, 0}, 6);
    softap_receive(ap, uplink, dot11_end(uplink, body + 6), 0, 8000);
    assert(next(ap, 8000) && downlink[0] == FC_AUTH && !le16(downlink + HEADER + 4));
    s.phase = STA_ASSOCIATING;
    size_t len = sta_request(&s, uplink);
    assert(len > HEADER + 4 + STA_FCS && len + 20 <= sizeof(uplink));
    if (id) {
        ie_reader_t tags = {uplink + HEADER + 4, len - HEADER - 4 - STA_FCS};
        const uint8_t *tag;
        while ((tag = ie_next(&tags)) && tag[0] != 48) {}
        // One pairwise cipher and AKM, zero IDs, then the group management cipher.
        assert(tag && tag[1] == 26 && !le16(tag + 22));
        uint8_t *rsn = uplink + (tag - uplink);
        memmove(rsn + 40, rsn + 24, uplink + len - STA_FCS - (rsn + 24));
        rsn[1] += 16;
        put16(rsn + 22, 1);
        memcpy(rsn + 24, id, 16);
        len = dot11_end(uplink, uplink + len - STA_FCS + 16);
    }
    unsigned before = online;
    softap_receive(ap, uplink, len, 0, 8100);
    assert(next(ap, 8100) && downlink[0] == FC_ASSOC_RESP && online == before);
    return le16(downlink + HEADER + 2);
}

static void sae_cache(softap_t *ap, station_t *sta, const softap_config_t *cfg)
{
    const uint8_t *id = sae_pmkid;
    uint8_t other[16];
    memcpy(other, id, sizeof(other));
    other[0] ^= 1;
    assert(resume_status(ap, sta, NULL, false) == 53);
    assert(resume_status(ap, sta, other, false) == 53);
    assert(resume_status(ap, sta, id, true) == 53);
    advance_sec = 3600;
    assert(resume_status(ap, sta, id, false) == 53); // Before hostap polls timers
    advance_sec = 0;
    assert(!resume_status(ap, sta, id, false));
    // Even the matching client needs a new four-way handshake.
    softap_client_t client;
    assert(softap_client(ap, sta->aid, &client) && !client.online);
    softap_t *restart = softap_create(cfg);
    assert(restart && next(restart, 0) && downlink[0] == FC_BEACON);
    assert(resume_status(restart, sta, id, false) == 53);
    softap_destroy(restart);
}

typedef enum {
    NEW_SAE, RESUME_SAE, STALE_ID, STALE_DEAUTH, TWO_REJECTIONS, INVALID_IE, OPEN_REJECTED
} sae_path_t;

static void sae_rejoin(softap_t *ap, const uint8_t mac[6], cedar_pmksa_t *session,
                       sae_path_t path, int64_t us)
{
    station_t sta;
    int64_t ms = us / 1000;
    int64_t limit = session->expires;
    uint8_t previous[16];
    memcpy(previous, session->keys.pmkid, 16);
    sae_start(&sta, mac, false, session, false);
    size_t n = next(ap, us);
    assert(n && downlink[0] == FC_BEACON && sta_receive(&sta, downlink, n, ms) == STA_FOUND);
    assert(!memcmp(session, &(cedar_pmksa_t){0}, sizeof(*session)));
    unsigned open = 0, commits = 0, rejected = 0;
    for (unsigned i = 0; i < 5; ++i) {
        assert(sta_tick(&sta, ms) == STA_SEND_REQUEST);
        n = sta_request(&sta, uplink);
        assert(n);
        if (uplink[0] == FC_AUTH) {
            open += le16(uplink + HEADER) == 0;
            commits += le16(uplink + HEADER) == 3 && le16(uplink + HEADER + 2) == 1;
        }
        softap_receive(ap, uplink, n, 0, us);
        n = next(ap, us);
        assert(n);
        if (path == OPEN_REJECTED && downlink[0] == FC_AUTH && !le16(downlink + HEADER)) {
            // A WPA3-only AP can reject Open System before seeing the PMKID.
            ++rejected;
            put16(downlink + HEADER + 4, 13);
        } else if (downlink[0] == FC_ASSOC_RESP && le16(downlink + HEADER + 2) == 53) {
            ++rejected;
            if (path == INVALID_IE) {
                put16(downlink + HEADER + 2, 40);
            }
            if (path == TWO_REJECTIONS) {
                assert(sta_receive(&sta, downlink, n, ms) == STA_IDLE && sta.retrying_sae);
            }
            if (path == STALE_DEAUTH || path == TWO_REJECTIONS) {
                downlink[0] = FC_DEAUTH;
                put16(downlink + HEADER, 49);
                n = HEADER + 2 + STA_FCS;
            }
        }
        sta_event_t event = sta_receive(&sta, downlink, n, ms);
        if (event == STA_HANDSHAKE) {
            break;
        }
        assert(event == STA_IDLE);
    }
    assert(open == (path != NEW_SAE) && commits == (path != RESUME_SAE));
    assert(rejected == (path >= STALE_ID) && !sta.retrying_sae);
    assert(sta.phase == STA_SECURING && !session->expires);
    handshake_at(ap, &sta, true, us + 1000);
    assert(personal_uses_sae(sta.security) && personal_uses_pmf(sta.security));
    assert(session->expires > 0 && !memcmp(sae_pmkid, session->keys.pmkid, 16));
    assert((session->expires == limit) == (path == RESUME_SAE));
    assert(!memcmp(previous, sae_pmkid, 16) == (path == RESUME_SAE));
    exchange(ap, &sta, us + 3000);
    leave(ap, &sta, us + 4000);
    sta_deinit(&sta);
}

static void sae_no_reply(softap_t *ap, cedar_pmksa_t *session, int64_t us)
{
    station_t sta;
    sae_start(&sta, phone, false, session, false);
    size_t n = next(ap, us);
    assert(n && downlink[0] == FC_BEACON && sta_receive(&sta, downlink, n, us / 1000) == STA_FOUND);
    // Drop every response. A cached join can restart as full SAE only
    // once, even if the peer also stays silent during that exchange.
    for (unsigned i = 0; i < 8; ++i) {
        assert(sta_tick(&sta, sta.deadline_ms) == STA_SEND_REQUEST);
        assert(sta_request(&sta, uplink) && uplink[0] == FC_AUTH);
        assert(le16(uplink + HEADER) == (i < 4 ? 0 : 3));
        assert(le16(uplink + HEADER + 2) == 1);
        assert(personal_uses_sae(sta.security) && !session->expires);
    }
    assert(sta_tick(&sta, sta.deadline_ms) == STA_NO_RESPONSE);
    assert(sta.phase == STA_SCANNING && !personal_has_ptk(sta.security));
    assert(!memcmp(session, &(cedar_pmksa_t){0}, sizeof(*session)));
    sta_deinit(&sta);
}

static void sae_reconnects(const softap_config_t *cfg)
{
    softap_t *ap = softap_create(cfg);
    cedar_pmksa_t session = {0};
    int64_t us = 2000;
    assert(ap);
    sae_rejoin(ap, phone, &session, NEW_SAE, us);
    for (sae_path_t path = RESUME_SAE; path <= OPEN_REJECTED; ++path) {
        if (path != RESUME_SAE) {
            softap_destroy(ap);
            ap = softap_create(cfg);
            assert(ap);
        }
        advance_sec += 60;
        us += SOFTAP_BEACON_US;
        sae_rejoin(ap, phone, &session, path, us);
    }
    enum { EXPIRE, DIFFERENT_AP, DIFFERENT_MAC, DIFFERENT_SSID, OTHER_PWE };
    for (unsigned test = EXPIRE; test <= OTHER_PWE; ++test) {
        if (test == DIFFERENT_MAC) session.local[5] ^= 1;
        if (test == DIFFERENT_AP) session.ap[5] ^= 1;
        if (test == DIFFERENT_SSID) session.ssid[0] ^= 1;
        if (test == OTHER_PWE) session.h2e = !session.h2e;
        advance_sec += test == EXPIRE ? 3600 : 60;
        us += SOFTAP_BEACON_US;
        sae_rejoin(ap, phone, &session, NEW_SAE, us);
    }
    sae_no_reply(ap, &session, us + SOFTAP_BEACON_US);
    advance_sec = 0;
    cedar_pmksa_clear(&session);
    softap_destroy(ap);
}

static void sae_cache_limit(const softap_config_t *cfg)
{
    softap_t *ap = softap_create(cfg);
    cedar_pmksa_t sessions[SOFTAP_MAX_CLIENTS + 1] = {0};
    uint8_t mac[SOFTAP_MAX_CLIENTS + 1][6];
    int64_t us = 2000;
    assert(ap);
    // Each peer leaves before the next one joins. Only the cached
    // sessions count towards the limit here, never the live AIDs.
    for (unsigned i = 0; i <= SOFTAP_MAX_CLIENTS; ++i) {
        if (i == SOFTAP_MAX_CLIENTS) {
            advance_sec += 60;
            sae_rejoin(ap, mac[0], &sessions[0], RESUME_SAE, us);
            us += SOFTAP_BEACON_US;
        }
        memcpy(mac[i], phone, 6);
        mac[i][5] += i;
        sae_rejoin(ap, mac[i], &sessions[i], NEW_SAE, us);
        us += SOFTAP_BEACON_US;
    }
    advance_sec += 60;
    for (unsigned i = 1; i <= SOFTAP_MAX_CLIENTS; ++i) {
        sae_rejoin(ap, mac[i], &sessions[i], RESUME_SAE, us);
        us += SOFTAP_BEACON_US;
    }
    sae_rejoin(ap, mac[0], &sessions[0], STALE_ID, us);
    advance_sec = 0;
    for (unsigned i = 0; i <= SOFTAP_MAX_CLIENTS; ++i) {
        cedar_pmksa_clear(&sessions[i]);
    }
    softap_destroy(ap);
}

static void enhanced_open(void)
{
    softap_config_t cfg = lab;
    cfg.ht20 = cfg.wmm = cfg.owe = true;
    assert(!softap_create(&cfg));
    cfg.pmf = CEDAR_PMF_REQUIRED;
    cfg.pmk = (uint8_t[32]){1};
    assert(!softap_create(&cfg));
    cfg.pmk = NULL;
    softap_t *ap = softap_create(&cfg);
    assert(ap);
    station_t clients[2];
    for (unsigned i = 0; i < 2; ++i) {
        station_t *s = &clients[i];
        const uint8_t addr[] = {2, 8, 9, 0, 1, 1 + i};
        int64_t now = 1000 + i * 4000;
        join_at(ap, s, addr, now, NULL, HT_PEER, TX_CCK_1, USE_OWE | (i ? USE_SCAN : 0));
        handshake_at(ap, s, true, now + 1000);
        assert(personal_uses_pmf(s->security) && !personal_uses_sae(s->security));
        exchange(ap, s, now + 2000);
    }
    assert(clients[0].aid != clients[1].aid);
    check_renewal(ap, &clients[0], &clients[1], 10000);
    sta_deinit(&clients[0]);
    sta_deinit(&clients[1]);
    softap_destroy(ap);
    puts("PASS  Two Enhanced Open clients, scan selection, protected traffic and group renewal");
}

static void sae_ap(void)
{
    softap_config_t cfg = lab;
    cfg.password = lab_password;
    cfg.ht20 = cfg.wmm = true;
    cfg.pwe = CEDAR_SAE_HUNT;
    assert(!softap_create(&cfg)); // No PMF
    cfg.pmf = CEDAR_PMF_OPTIONAL;
    assert(!softap_create(&cfg)); // SAE-only requires PMF
    cfg.pmf = CEDAR_PMF_REQUIRED;
    for (unsigned i = 0; i < 3; ++i) {
        cfg.pwe = i == 0 ? CEDAR_SAE_HUNT : CEDAR_SAE_H2E;
        softap_t *ap = softap_create(&cfg);
        assert(ap);
        station_t sta;
        sae_client(ap, &sta, i != 0, i == 2, NULL, false);
        if (i < 2) {
            leave(ap, &sta, 7000);
            softap_client_t client;
            assert(!softap_client(ap, sta.aid, &client));
            sae_cache(ap, &sta, &cfg);
        }
        sta_deinit(&sta);
        softap_destroy(ap);
        if (i < 2) {
            sae_reconnects(&cfg);
            sae_cache_limit(&cfg);
        }
    }
    puts("PASS  WPA3 SoftAP, SAE methods, exact retries, invalid credentials, PMF and protected traffic");
    puts("PASS  SAE resumption checks PMKID, peer, expiration and AP lifetime before a new handshake");
    puts("PASS  Station resumes SAE once, renews after AP restart and skips expired or unrelated sessions");
    puts("PASS  Rejected or unanswered cached authentication retries full SAE once and discards stale keys");
    puts("PASS  SoftAP retains four SAE sessions and renews the oldest after a fifth client");

    cfg.pwe = CEDAR_SAE_BOTH;
    cfg.pmf = CEDAR_PMF_OPTIONAL;
    cfg.pmk = (uint8_t[32]){4, 9, 2};
    station_t sae, psk;
    softap_t *ap = softap_create(&cfg);
    assert(ap);
    sae_client(ap, &sae, true, false, NULL, false);
    join_at(ap, &psk, (const uint8_t[6]){2, 8, 9}, 7000, cfg.pmk, HT_PEER, TX_CCK_1, DISABLE_PMF);
    handshake_at(ap, &psk, true, 8000);
    assert(!personal_uses_sae(psk.security) && !personal_uses_pmf(psk.security));
    assert(psk.aid != sae.aid);
    exchange(ap, &psk, 9000);
    check_renewal(ap, &sae, &psk, 10000);
    sta_deinit(&psk);
    sta_deinit(&sae);
    softap_destroy(ap);
    puts("PASS  Transition SoftAP isolates WPA2 and SAE client keys and renews group keys on departure");
}

static void pmf_policy(void)
{
    softap_config_t cfg = lab;
    cfg.pmf = CEDAR_PMF_REQUIRED;
    assert(!softap_create(&cfg));
    cfg.pmk = (const uint8_t[32]){13, 17, 19};
    for (unsigned i = 0; i < 3; ++i) {
        cfg.pmf = i ? CEDAR_PMF_OPTIONAL : CEDAR_PMF_REQUIRED;
        softap_t *ap = softap_create(&cfg);
        assert(ap);
        station_t s;
        join_at(ap, &s, phone, 1000, cfg.pmk, LEGACY_PEER, TX_CCK_1,
                i == 2 ? DISABLE_PMF : i ? REQUIRE_PMF : 0);
        handshake(ap, &s, true);
        assert(personal_uses_pmf(s.security) == (i != 2));
        softap_client_t client;
        assert(softap_client(ap, s.aid, &client) && client.pmf == (i != 2));
        assert(!personal_set_pmf(s.security, CEDAR_PMF_OFF));
        exchange(ap, &s, 6000);
        sta_deinit(&s);
        softap_destroy(ap);
    }
    puts("PASS  WPA2 PMF required, optional and legacy admission with authenticated group keys");
}

static void pmf_session(void)
{
    softap_config_t cfg = lab;
    cfg.pmf = CEDAR_PMF_REQUIRED;
    cfg.pmk = (const uint8_t[32]){13, 17, 19};
    softap_t *ap = softap_create(&cfg);
    assert(ap);
    station_t s;
    join(ap, &s, phone, 1000, cfg.pmk);
    handshake(ap, &s, true);
    unsigned aid = s.aid;
    uint8_t withdrawal[HEADER + 2 + STA_FCS] = {0};
    uint8_t *body = dot11_start(&s, withdrawal, FC_DEAUTH, 0, s.bssid);
    put16(body, 3);
    softap_receive(ap, withdrawal, sizeof(withdrawal), 0, 6000);
    softap_client_t client;
    assert(softap_client(ap, aid, &client) && client.online && client.pmf);
    memcpy(withdrawal + TA, lab.mac, 6);
    memcpy(withdrawal + RA, phone, 6);
    assert(sta_receive(&s, withdrawal, sizeof(withdrawal), 6) == STA_IDLE && !up);
    put16(body, 7);
    assert(sta_receive(&s, withdrawal, sizeof(withdrawal), 7) == STA_IDLE && up);
    assert(up == HEADER + 4 + 16 + STA_FCS && uplink[0] == FC_ACTION && (uplink[1] & PROTECTED));
    int64_t deadline = s.sa_query.until_ms;
    assert(deadline == 7 + SA_QUERY_MS);
    softap_receive(ap, uplink, up, 0, 7100);
    softap_receive(ap, uplink, up, 0, 7200);
    up = 0;
    size_t n = next(ap, 7300);
    assert(n && !meta.key_slot && downlink[0] == FC_ACTION && (downlink[1] & PROTECTED));
    downlink[32] ^= 1;
    assert(sta_receive(&s, downlink, n, 8) == STA_IDLE && s.sa_query.until_ms == deadline);
    downlink[32] ^= 1;
    assert(sta_receive(&s, downlink, n, 9) == STA_IDLE && !s.sa_query.until_ms);
    assert(!next(ap, 9500));
    exchange(ap, &s, 10000);
    assert(softap_disconnect(ap, aid) && !softap_client(ap, aid, &client));
    n = next(ap, 11000);
    assert(n == HEADER + 2 + 16 + STA_FCS && (downlink[1] & PROTECTED));
    assert(!meta.key_slot);
    assert(sta_receive(&s, downlink, n, 11) == STA_DISCONNECTED && s.reason == 3);
    softap_tx_complete(ap, &meta, 0, true);
    sta_deinit(&s);
    join(ap, &s, phone, 12000, cfg.pmk);
    assert(s.aid == aid);
    handshake_at(ap, &s, true, 14000);
    leave(ap, &s, 15000);
    assert(!softap_client(ap, aid, &client));
    sta_deinit(&s);
    softap_destroy(ap);
    puts("PASS  PMF rejects unsigned teardown, authenticates SA Query and protects both departures");
}

static sta_event_t clock_beacon(softap_t *ap, station_t *s, uint8_t timestamp, int64_t now)
{
    size_t n = next(ap, now * 1000);
    assert(n && downlink[0] == FC_BEACON);
    memset(downlink + HEADER, 0, 8);
    downlink[HEADER + 2] = timestamp;
    up = 0;
    return sta_receive(s, downlink, n, now);
}

static void restarted_ap(void)
{
    for (unsigned mode = 0; mode < 3; ++mode) {
        bool secure = mode > 0, pmf = mode == 2;
        softap_config_t cfg = lab;
        cfg.pmf = pmf ? CEDAR_PMF_REQUIRED : CEDAR_PMF_OFF;
        cfg.pmk = secure ? (const uint8_t[32]){13, 17, 19} : NULL;
        softap_t *ap = softap_create(&cfg);
        assert(ap);
        station_t s;
        join(ap, &s, phone, 1000, cfg.pmk);
        if (secure) {
            handshake(ap, &s, true);
        }
        assert(personal_uses_pmf(s.security) == pmf);
        assert(clock_beacon(ap, &s, 9, 200) == STA_IDLE && !up);
        assert(clock_beacon(ap, &s, 10, 400) == STA_IDLE && !up);
        // The clock ran backwards. An AP that still has the keys answers.
        assert(clock_beacon(ap, &s, 1, 600) == STA_IDLE && !!up == pmf);
        assert(!!s.sa_query.until_ms == pmf);
        if (pmf) {
            softap_receive(ap, uplink, up, 0, 601000);
            size_t n = next(ap, 602000);
            assert(n && downlink[0] == FC_ACTION);
            assert(sta_receive(&s, downlink, n, 602) == STA_IDLE && !s.sa_query.until_ms);
            assert(clock_beacon(ap, &s, 2, 800) == STA_IDLE && !up);
            // This time nobody answers. Later beacons do not extend the wait.
            assert(clock_beacon(ap, &s, 0, 1000) == STA_IDLE && up);
            assert(clock_beacon(ap, &s, 1, 1200) == STA_IDLE);
            assert(s.sa_query.until_ms == 1000 + SA_QUERY_MS);
            assert(sta_tick(&s, 1000 + SA_QUERY_MS) == STA_DISCONNECTED && s.reason == 2);
            assert(!s.ap_clock);
        } else {
            // Data from the AP keeps the link. Silence ends it.
            assert(s.ap_check_ms == 3600);
            exchange(ap, &s, 601000);
            assert(!s.ap_check_ms && sta_tick(&s, 3600) == STA_IDLE);
            assert(clock_beacon(ap, &s, 0, 3700) == STA_IDLE && s.ap_check_ms == 6700);
            assert(sta_tick(&s, 6699) == STA_IDLE);
            assert(sta_tick(&s, 6700) == STA_DISCONNECTED && s.reason == 2 && !s.ap_check_ms);
        }
        sta_deinit(&s);
        softap_destroy(ap);
    }
    puts("PASS  A backward AP clock checks for lost keys or association and drops a link the AP has forgotten");
}

static void association_comeback(void)
{
    softap_config_t cfg = lab;
    cfg.pmf = CEDAR_PMF_OPTIONAL;
    cfg.pmk = (const uint8_t[32]){1, 4, 9};
    softap_t *ap = softap_create(&cfg);
    station_t live, reconnect;
    join(ap, &live, phone, 1000, cfg.pmk);
    handshake(ap, &live, true);
    unsigned epoch = softap_epoch(ap);
    assert(sta_init(&reconnect, phone, cfg.ssid, cfg.channel));
    assert(sta_secure(&reconnect, PERSONAL_WPA2, cfg.pmk, send));
    reconnect.scan_mode = STA_SCAN_ACTIVE;
    assert(sta_tick(&reconnect, 10) == STA_TUNE && sta_probe(&reconnect, 10));
    softap_receive(ap, uplink, up, 0, 10000);
    up = 0;
    size_t n = next(ap, 10000);
    assert(n && sta_receive(&reconnect, downlink, n, 10) == STA_FOUND);
    for (int ms = 11; ms <= 12; ++ms) {
        assert(sta_tick(&reconnect, ms) == STA_SEND_REQUEST);
        size_t len = sta_request(&reconnect, uplink);
        softap_receive(ap, uplink, len, 0, ms * 1000);
        n = next(ap, ms * 1000);
        assert(n && sta_receive(&reconnect, downlink, n, ms) == STA_IDLE);
        assert(softap_epoch(ap) == epoch);
    }
    assert(reconnect.phase == STA_ASSOCIATING && reconnect.deadline_ms > 12 + SA_QUERY_MS);
    n = next(ap, 12000);
    assert(n && downlink[0] == FC_ACTION && (downlink[1] & PROTECTED));
    assert(sta_receive(&live, downlink, n, 13) == STA_IDLE);
    assert(up && (uplink[1] & PROTECTED));
    softap_receive(ap, uplink, up, 0, 14000);
    up = 0;
    softap_tick(ap, 15000);
    exchange(ap, &live, 16000);
    int64_t ms = reconnect.deadline_ms;
    assert(sta_tick(&reconnect, ms - 1) == STA_IDLE);
    assert(sta_tick(&reconnect, ms) == STA_SEND_REQUEST);
    size_t len = sta_request(&reconnect, uplink);
    softap_receive(ap, uplink, len, 0, ms * 1000);
    assert(next(ap, ms * 1000) && downlink[0] == FC_BEACON);
    n = next(ap, ms * 1000);
    assert(n && le16(downlink + HEADER + 2) == 30);
    assert(sta_receive(&reconnect, downlink, n, ms) == STA_IDLE);
    assert(next(ap, ms * 1000) && downlink[0] == FC_ACTION);
    // A real restart left no station to answer the second query.
    ms = reconnect.deadline_ms;
    assert(sta_tick(&reconnect, ms) == STA_SEND_REQUEST);
    len = sta_request(&reconnect, uplink);
    softap_receive(ap, uplink, len, 0, ms * 1000);
    assert(next(ap, ms * 1000) && downlink[0] == FC_BEACON);
    n = next(ap, ms * 1000);
    assert(n && sta_receive(&reconnect, downlink, n, ms) == STA_HANDSHAKE);
    handshake_at(ap, &reconnect, true, ms * 1000 + 2000);
    assert(softap_epoch(ap) == epoch + 1);
    sta_deinit(&live);
    sta_deinit(&reconnect);
    softap_destroy(ap);
    puts("PASS  PMF association comeback preserves a responsive peer and permits a fresh restart");
}

#ifdef CONFIG_CEDARMAC_AP_WDS
static void ap_wds(bool secure, bool relay)
{
    const uint8_t key[32] = {3, 1, 4};
    const uint8_t other[6] = {2, 1, 2, 3, 4, 99};
    cedarmac_ap_wds_config_t routes = {.count = bridge.count};
    for (unsigned i = 0; i < routes.count; ++i) {
        memcpy(routes.routes[i].station, phone, 6);
        memcpy(routes.routes[i].client, bridge.clients[i], 6);
    }
    softap_config_t cfg = lab;
    cfg.wds = &routes;
    cfg.pmk = secure ? key : NULL;
    cfg.relay = relay;
    cfg.wmm = cfg.ht20 = true;
    softap_t *ap = softap_create(&cfg);
    assert(ap);
    station_t s, peer;
    join_at(ap, &s, phone, 1000, cfg.pmk, HT_PEER, TX_CCK_1, USE_WDS);
    if (secure) {
        handshake(ap, &s, true);
    }
    join(ap, &peer, other, 2000, cfg.pmk);
    if (secure) {
        handshake(ap, &peer, true);
    }
    assert(!wired_len);
    uint8_t eth[STA_MAX_ETHERNET] = {[12] = 8, [14] = 0x45, [15] = 0xc0};
    for (unsigned i = 0; i <= bridge.count; ++i) {
        const uint8_t *addr = i ? bridge.clients[i - 1] : phone;
        memcpy(eth, lab.mac, 6);
        memcpy(eth + 6, addr, 6);
        size_t n = sta_encapsulate(&s, eth, sizeof(eth), uplink);
        assert(n && (uplink[1] & 3) == 3 && same(uplink + HEADER, addr));
        assert(!softap_receive(ap, uplink, 29 + STA_FCS, 0, 11000));
        assert(!softap_receive(ap, uplink, 31 + STA_FCS, 0, 11000));
        assert(softap_receive(ap, uplink, n, 0, 11000) == s.aid);
        check_packet(eth, sizeof(eth));
        uplink[1] |= RETRY;
        assert(!softap_receive(ap, uplink, n, 0, 11000) && !delivered.bytes);
        memcpy(eth, addr, 6);
        memcpy(eth + 6, lab.mac, 6);
        assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
        n = next(ap, 12000);
        assert(n && (downlink[1] & 3) == 3 && meta.aid == s.aid && same(downlink + RA, phone));
        assert(same(downlink + ADDR3, addr) && same(downlink + HEADER, lab.mac));
        assert(downlink[0] == FC_QOS_DATA && downlink[30] == wmm_tid(eth, sizeof(eth)));
        assert(!!(downlink[1] & PROTECTED) == secure);
        assert(sta_receive(&s, downlink, n, 12) == STA_DATA);
        if (i) {
            assert(!delivered.bytes && wired_len == sizeof(eth) && !memcmp(eth, wired, wired_len));
            wired_len = 0;
        } else {
            assert(!wired_len);
            check_packet(eth, sizeof(eth));
        }
    }
    // The route is pinned to the associated radio, even when another
    // member of this BSS can send ordinary data with its own valid key.
    peer.wds = &bridge;
    memcpy(eth, lab.mac, 6);
    memcpy(eth + 6, bridge.clients[0], 6);
    size_t n = sta_encapsulate(&peer, eth, 64, uplink);
    assert(n && !softap_receive(ap, uplink, n, 0, 13000) && !delivered.bytes);
    peer.wds = NULL;
    memcpy(eth, bridge.clients[1], 6);
    memcpy(eth + 6, other, 6);
    n = sta_encapsulate(&peer, eth, 64, uplink);
    assert(n && softap_receive(ap, uplink, n, 0, 14000) == (relay ? peer.aid : 0));
    n = next(ap, 14000);
    assert(!!n == relay && !delivered.bytes);
    if (relay) {
        assert(sta_receive(&s, downlink, n, 14) == STA_DATA);
        assert(wired_len == 64 && !memcmp(wired, eth, 64));
        wired_len = 0;
    }
    memcpy(eth, other, 6);
    memcpy(eth + 6, bridge.clients[0], 6);
    n = sta_encapsulate(&s, eth, 64, uplink);
    assert(n && softap_receive(ap, uplink, n, 0, 15000) == (relay ? s.aid : 0));
    n = next(ap, 15000);
    assert(!!n == relay);
    if (relay) {
        assert(sta_receive(&peer, downlink, n, 15) == STA_DATA);
        check_packet(eth, 64);
    }
    memcpy(eth, bridge.clients[0], 6);
    memcpy(eth + 6, lab.mac, 6);
    eth[12] = 0x81;
    assert(softap_ethernet(ap, eth, 64) == SOFTAP_TX_DROPPED);
    eth[12] = 8;
    assert(softap_disconnect(ap, s.aid));
    assert(softap_ethernet(ap, eth, 64) == SOFTAP_TX_DROPPED);
    sta_deinit(&s);
    sta_deinit(&peer);
    softap_destroy(ap);
    personal_poll();
}
#endif

static void secure(void)
{
    const uint8_t pmk[32] = {1, 3, 5, 7, 9};
    softap_config_t cfg = lab;
    cfg.pmk = pmk;
    softap_t *ap = softap_create(&cfg);
    assert(ap);
    station_t a, b;
    join(ap, &a, phone, 1000, (const uint8_t[32]){1});
    handshake(ap, &a, false);
    uint8_t eth[64] = {0};
    memcpy(eth, phone, 6);
    memcpy(eth + 6, lab.mac, 6);
    eth[12] = 8;
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_DROPPED);
    softap_tick(ap, 13000000);
    sta_deinit(&a);
    softap_destroy(ap);
    ap = softap_create(&cfg);
    assert(ap);
    join(ap, &a, phone, 1000, pmk);
    handshake(ap, &a, true);
    const uint8_t second[6] = {2, 1, 2, 3, 4, 99};
    join(ap, &b, second, 2000, pmk);
    handshake(ap, &b, true);
    exchange(ap, &a, 12000);
    exchange(ap, &b, 13000);
    // An authorized client still cannot inject clear data or another
    // peer's ciphertext into the local IP stack.
    station_t clear = a;
    clear.security = NULL;
    memcpy(eth, lab.mac, 6);
    memcpy(eth + 6, phone, 6);
    size_t len = sta_encapsulate(&clear, eth, sizeof(eth), uplink);
    assert(len && !(uplink[1] & PROTECTED));
    softap_receive(ap, uplink, len, 0, 16000);
    assert(!delivered.bytes);
    len = sta_encapsulate(&a, eth, sizeof(eth), uplink);
    assert(len);
    memcpy(uplink + TA, second, 6);
    softap_receive(ap, uplink, len, 0, 16000);
    assert(!delivered.bytes);
    check_renewal(ap, &a, &b, 17000);
    puts("PASS  WPA2 SoftAP refreshes the group key when a client leaves");
    sta_deinit(&a);
    sta_deinit(&b);
    softap_destroy(ap);
    personal_poll();
    puts("PASS  WPA2 SoftAP wrong key, simultaneous CCMP joins, integrity and controlled port");
}

static unsigned blocked;
static uint8_t held_reply[STA_MAX_TX];
static size_t held_len;

static bool busy_slot(const uint8_t *frame, size_t len)
{
    assert(len <= sizeof(held_reply) && tx_clear_key_reply(frame, len));
    if (!blocked++) {
        memcpy(held_reply, frame, len);
        held_len = len;
    } else {
        assert(held_len == len && !memcmp(frame, held_reply, len));
    }
    return false;
}

static void busy_handshake(void)
{
    const uint8_t pmk[32] = {13, 3, 11};
    softap_config_t cfg = lab;
    cfg.pmk = pmk;
    enum { RELEASE, SLOT_EXPIRED, HANDSHAKE_EXPIRED, CANCEL, STOP };
    for (unsigned result = RELEASE; result <= STOP; ++result) {
        unsigned before = online;
        softap_t *ap = softap_create(&cfg);
        station_t s;
        join(ap, &s, phone, 1000, pmk);
        for (unsigned turn = 0; turn < 2; ++turn) {
            int64_t ms = 5 + turn * 10;
            softap_tick(ap, ms * 1000);
            size_t n = next(ap, ms * 1000);
            assert(n && downlink[0] == FC_DATA);
            s.submit = busy_slot;
            blocked = 0;
            assert(sta_receive(&s, downlink, n, ms) == STA_IDLE);
            assert(blocked == 1 && !personal_failed(s.security));
            uint32_t epoch = s.tx_epoch;
            assert(sta_receive(&s, downlink, n, ms + 1) == STA_IDLE);
            assert(blocked == 1 && s.tx_epoch == epoch);
            assert(sta_tick(&s, ms + 2) == STA_IDLE && blocked == 2);
            assert(s.phase == STA_SECURING && online == before && !up);
            uint8_t ip[64] = {[12] = 8};
            memcpy(ip + 6, phone, 6);
            assert(!sta_encapsulate(&s, ip, sizeof(ip), downlink));
            s.submit = send;
            if (turn && result != RELEASE) {
                if (result == SLOT_EXPIRED) {
                    assert(sta_tick(&s, ms + 100) == STA_KEY_FAILED);
                } else if (result == HANDSHAKE_EXPIRED) {
                    s.deadline_ms = ms + 3;
                    assert(sta_tick(&s, s.deadline_ms) == STA_KEY_FAILED);
                } else if (result == CANCEL) {
                    assert(sta_link_lost(&s, ms + 3) == STA_DISCONNECTED);
                } else {
                    break; // Deinitialize with the final reply still pending.
                }
                assert(!personal_has_ptk(s.security) && !s.key_reply.frame && !up && online == before);
                assert(sta_tick(&s, s.retry_after_ms) == STA_TUNE && !up);
                break;
            }
            assert(sta_tick(&s, ms + 3) == (turn ? STA_CONNECTED : STA_IDLE));
            assert(up == held_len && !memcmp(held_reply, uplink, up) && s.tx_epoch == epoch);
            softap_receive(ap, uplink, up, 0, (ms + 4) * 1000);
            up = 0;
            assert(sta_tick(&s, ms + 5) == STA_IDLE && !up);
        }
        if (result == RELEASE) {
            softap_tick(ap, 21000);
            assert(online == before + 1);
            exchange(ap, &s, 22000);
        }
        sta_deinit(&s);
        softap_destroy(ap);
    }
    puts("PASS  WPA2 busy control queue holds both key replies, gates IP and cancels on link loss or timeout");
}

static void shared_station(void)
{
    const uint8_t station[] = {2, 2, 0, 1, 0, 1};
    softap_config_t cfg = lab;
    cfg.wmm = cfg.ht20 = true;
    cfg.pmk = (const uint8_t[32]){1, 3, 5};
    softap_t *local = softap_create(&cfg);
    station_t client, sta;
    join_as(local, &client, phone, 1000, cfg.pmk, HT_PEER);
    handshake(local, &client, true);
    unsigned epoch = softap_epoch(local);
    cfg.mac[5]++;
    cfg.pmk = (const uint8_t[32]){2, 4, 6};
    for (int i = 0; i < 4; ++i) {
        softap_t *router = softap_create(&cfg);
        join_as(router, &sta, station, 1000, cfg.pmk, HT_PEER);
        handshake(router, &sta, true);
        assert(sta_share_channel(&sta, cfg.channel));
        assert(!same(client.bssid, sta.bssid));
        exchange(router, &sta, 8000);
        exchange(local, &client, 8000 + i * 2000);
        assert(sta_tick(&sta, sta.deadline_ms) == STA_DISCONNECTED);
        sta_deinit(&sta);
        softap_destroy(router);
        softap_tick(local, 9000 + i * 2000);
        assert(epoch == softap_epoch(local));
        exchange(local, &client, 9000 + i * 2000);
    }
    sta_deinit(&client);
    softap_destroy(local);
    personal_poll();
    puts("PASS  AP/STA WPA2 client keeps protected unicast and group traffic through four uplink resets");
}

static void disconnect_members(void)
{
    softap_t *ap = softap_create(&lab);
    station_t a, b;
    const uint8_t second[] = {2, 7, 8, 9, 10, 11};
    join(ap, &a, phone, 1000, NULL);
    join(ap, &b, second, 2000, NULL);
    assert(!softap_disconnect(ap, 3) && !softap_disconnect(ap, 5));
    assert(softap_disconnect(ap, a.aid) && !softap_disconnect(ap, a.aid));
    softap_client_t c;
    assert(!softap_client(ap, a.aid, &c) && softap_client(ap, b.aid, &c) && c.online);
    size_t n = next(ap, 3000);
    assert(n == HEADER + 2 + STA_FCS && downlink[0] == FC_DEAUTH);
    assert(same(downlink + RA, phone) && same(downlink + TA, lab.mac));
    assert(sta_receive(&b, downlink, n, 3) == STA_IDLE);
    assert(sta_receive(&a, downlink, n, 3) == STA_DISCONNECTED && a.reason == 3);
    exchange(ap, &b, 4000);
    assert(softap_disconnect(ap, 0) && !softap_client(ap, b.aid, &c));
    n = next(ap, 5000);
    assert(n && sta_receive(&b, downlink, n, 5) == STA_DISCONNECTED && !next(ap, 5000));
    assert(softap_disconnect(ap, 0) && !next(ap, 6000));
    softap_destroy(ap);
    puts("PASS  SoftAP releases one local member by AID or all members and preserves other links");
}

static bool transition_tune(uint8_t channel, bool visit)
{
    return channel == (visit ? 11 : lab.channel);
}

static const cedarmac_neighbor_t destination = {
    .bssid = {2, 3, 5, 7, 11, 14}, .operating_class = 81, .channel = 11, .phy_type = 7,
    .has_preference = true, .preference = 200,
};

static void sleeping_transition(void)
{
    const uint8_t key[32] = {9, 21, 11};
    softap_config_t cfg = lab;
    cfg.pmk = key;
    softap_t *ap = softap_create(&cfg);
    station_t s;
    cedarmac_neighbor_t excluded = destination;
    excluded.preference = 0;
    assert(softap_set_neighbors(ap, &excluded, 1) && softap_set_btm(ap, true));
    join_at(ap, &s, phone, 1000, key, LEGACY_PEER, TX_CCK_1, USE_BTM);
    handshake(ap, &s, true);
    s.mobility.tune = transition_tune;
    size_t n = sta_null_data(&s, uplink, true);
    softap_receive(ap, uplink, n, 0, 7000);
    assert(softap_transition(ap, s.aid, 8000) && !next(ap, 8000));
    assert(!softap_transition(ap, s.aid, 9000));
    cedarmac_transition_t request;
    assert(softap_transition_result(ap, s.aid, &request) && request.token);
    uint8_t *p = dot11_start(&s, uplink, FC_ACTION, 0, lab.mac);
    memcpy(p, (uint8_t[]){10, 8, request.token, 7, 0}, 5);
    softap_receive(ap, uplink, dot11_end(uplink, p + 5), 0, 10000);
    assert(softap_transition_result(ap, s.aid, &request) && !request.answered);
    int64_t now = 8 * SOFTAP_BEACON_US;
    n = next(ap, now);
    assert(n && downlink[0] == FC_BEACON && sta_receive(&s, downlink, n, now / 1000) == STA_IDLE);
    assert(tim.unicast && !tim.group && !next(ap, now));
    // Fetch one request by PS-Poll. The queued data must stay protected.
    uint8_t eth[60] = {[12] = 8}, poll[20] = {0xa4};
    memcpy(eth, s.mac, 6);
    memcpy(eth + 6, lab.mac, 6);
    assert(softap_ethernet(ap, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    memcpy(poll + RA, lab.mac, 6);
    memcpy(poll + TA, s.mac, 6);
    put16(poll + 2, 0xc000 | s.aid);
    softap_receive(ap, poll, sizeof(poll), 0, now);
    n = next(ap, now);
    assert(n && downlink[0] == FC_ACTION && downlink[1] == 0x20 && !meta.key_slot);
    assert(downlink[HEADER + 2] == request.token && downlink[HEADER + 6] == 43);
    assert(sta_receive(&s, downlink, n, now / 1000) == STA_IDLE && !next(ap, now));
    assert(sta_btm_step(&s, now / 1000, true, false) == STA_IDLE && !up && s.btm.phase == BTM_REPLY);
    n = sta_null_data(&s, uplink, false);
    softap_receive(ap, uplink, n, 0, now + 1000);
    sta_btm_step(&s, now / 1000 + 2, true, true);
    assert(up);
    softap_receive(ap, uplink, up, 0, now + 2000);
    up = 0;
    sta_btm_ack(&s, true);
    assert(softap_transition_result(ap, s.aid, &request) && request.answered);
    assert(request.status == BTM_NO_TARGET && !s.roam.phase);
    n = next(ap, now + 3000);
    assert(n && (downlink[1] & PROTECTED));
    assert(sta_receive(&s, downlink, n, now / 1000 + 3) == STA_DATA);
    check_packet(eth, sizeof(eth));
    n = sta_null_data(&s, uplink, true);
    softap_receive(ap, uplink, n, 0, now + 4000);
    assert(softap_transition(ap, s.aid, now + 5000));
    now += 51 * SOFTAP_BEACON_US;
    n = next(ap, now);
    assert(n && sta_receive(&s, downlink, n, now / 1000) == STA_IDLE && !tim.unicast);
    assert(softap_transition_result(ap, s.aid, &request) && !request.token);
    assert(softap_transition(ap, s.aid, now) && softap_set_neighbors(ap, &destination, 1));
    assert(softap_transition_result(ap, s.aid, &request) && !request.token);
    assert(softap_transition(ap, s.aid, now) && softap_set_btm(ap, false));
    assert(softap_transition_result(ap, s.aid, &request) && !request.token);
    assert(softap_set_btm(ap, true) && softap_transition(ap, s.aid, now));
    assert(!softap_switch_due(ap, 1, 3, now));
    assert(softap_transition_result(ap, s.aid, &request) && !request.token);
    n = sta_null_data(&s, uplink, false);
    softap_receive(ap, uplink, n, 0, now + 1000);
    assert(!next(ap, now + 1000));
    sta_deinit(&s);
    softap_destroy(ap);
    puts("PASS  Buffered 802.11v TIM, PS-Poll, wake before reply, expiry and neighbor changes");
}

static void assisted_move(softap_t *ap, softap_t *target, station_t *s)
{
    s->mobility.tune = transition_tune;
    s->scan_mode = STA_SCAN_PASSIVE;
    assert(s->btm.supported && s->rrm.supported == s->rrm.enabled);
    assert(!sta_btm_query(s, 10, NULL, 8));
    neighbor_list_t candidates = {.entries = {destination}, .count = 1};
    if (s->rrm.supported) {
        assert(sta_rrm_request(s, 7, false));
        sta_rrm_step(s, 7, true);
        assert(up && !sta_btm_query(s, 5, NULL, 7));
        softap_receive(ap, uplink, up, 0, 7500);
        up = 0;
        size_t n = next(ap, 7500);
        assert(n == HEADER + 3 + 18 + STA_FCS && downlink[0] == FC_ACTION);
        assert(sta_receive(s, downlink, n, 7) == STA_IDLE && !s->rrm.pending);
        assert(s->rrm.channels == (1u << destination.channel));
        assert(neighbors_read(&candidates, downlink + HEADER + 3, n - HEADER - 3 - STA_FCS));
        assert(candidates.count == 1 && same(candidates.entries[0].bssid, destination.bssid));
    }
    assert(sta_btm_query(s, 5, &candidates, 8));
    assert(!sta_btm_query(s, 5, NULL, 8));
    assert(sta_btm_step(s, 8, true, false) == STA_IDLE && !up);
    assert(sta_btm_step(s, 8, true, true) == STA_IDLE && s->btm.phase == BTM_WAIT);
    assert(up == HEADER + 4 + 18 + STA_FCS && !memcmp(uplink + HEADER, (uint8_t[]){10,6,1,5}, 4));
    softap_receive(ap, uplink, up, 0, 8000);
    up = 0;
    size_t n = next(ap, 8000);
    assert(n == HEADER + 7 + 18 + STA_FCS && downlink[0] == FC_ACTION);
    assert(!memcmp(downlink + HEADER, (uint8_t[]){10,7,1,3,0,0,50}, 7));
    assert(!softap_transition(ap, s->aid, 8000));
    downlink[HEADER + 2]++;
    assert(sta_receive(s, downlink, n, 8) == STA_IDLE && s->btm.phase == BTM_WAIT);
    downlink[HEADER + 2]--;
    assert(sta_receive(s, downlink, n, 8) == STA_IDLE && s->btm.phase == BTM_PICK);
    assert(sta_btm_step(s, 8, true, true) == STA_IDLE && s->btm.phase == BTM_VERIFY);
    assert(sta_roam_step(s, 8, true) == STA_IDLE && up && uplink[0] == FC_NULL);
    softap_receive(ap, uplink, up, 0, 8000);
    up = 0;
    sta_roam_ack(s, true, 8);
    assert(sta_roam_step(s, 9, true) == STA_IDLE && s->roam.phase == ROAM_LISTEN);
    n = next(target, 9000);
    assert(n && downlink[0] == FC_BEACON);
    assert(sta_receive(s, downlink, n, 9) == STA_IDLE && s->roam.offer);
    assert(sta_roam_step(s, 9, true) == STA_IDLE && s->btm.selected.offer && !s->roam.offer);
    assert(up && uplink[0] == FC_NULL && !(uplink[1] & POWER_MGMT));
    softap_receive(ap, uplink, up, 0, 9000);
    up = 0;
    sta_roam_ack(s, true, 9);
    assert(sta_btm_step(s, 9, true, true) == STA_IDLE && s->btm.phase == BTM_ACK);
    assert(same(s->bssid, lab.mac) && personal_ready(s->security));
    assert(up == HEADER + 11 + STA_FCS && !memcmp(uplink + HEADER, (uint8_t[]){10,8,1,0,0}, 5));
    assert(same(uplink + HEADER + 5, destination.bssid));
    cedarmac_transition_t result;
    softap_receive(ap, uplink, up - 1, 0, 9000);
    assert(softap_transition_result(ap, s->aid, &result) && !result.answered);
    softap_receive(ap, uplink, up, 0, 9000);
    up = 0;
    assert(softap_transition_result(ap, s->aid, &result) && result.answered);
    assert(result.query && result.candidates == 1 && result.reason == 5 && !result.status);
    assert(same(result.target, destination.bssid));
    assert(sta_btm_step(s, 10, true, true) == STA_IDLE && s->phase == STA_ASSOCIATED);
    sta_btm_ack(s, true);
    assert(sta_btm_step(s, 10, true, true) == STA_FOUND && !s->btm.phase && !s->btm.selected.offer);
}

static void reassociate(bool assisted)
{
    const uint8_t key[32] = {7, 11, 17};
    softap_config_t cfg = lab;
    cfg.pmk = key;
    cfg.wmm = cfg.ht20 = true;
    softap_t *first = softap_create(&cfg);
    station_t s;
    if (assisted) {
        assert(!softap_set_btm(first, true));
        assert(softap_set_neighbors(first, &destination, 1));
        assert(softap_set_btm(first, true));
    }
    join_at(first, &s, phone, 1000, key, HT_PEER, TX_CCK_1, assisted ? USE_BTM : 0);
    handshake(first, &s, true);
    s.scan_fallback = true;
    uint32_t epoch = s.tx_epoch;
    size_t old = exchange(first, &s, 7100);
    uint8_t previous[STA_MAX_TX];
    memcpy(previous, downlink, old);

    cfg.channel = 11;
    cfg.mac[5]++;
    cfg.pmk = NULL;
    softap_t *target = softap_create(&cfg);
    size_t n = next(target, 1000);
    assert(n && downlink[0] == FC_BEACON);
    assert(sta_reassociate(&s, downlink, n - STA_FCS, 11, 8) == STA_IDLE);
    assert(s.tx_epoch == epoch && personal_ready(s.security) && same(s.bssid, lab.mac));
    softap_destroy(target);

    cfg.pmk = key;
    target = softap_create(&cfg);
    if (assisted) {
        assisted_move(first, target, &s);
    } else {
        n = next(target, 1000);
        assert(sta_reassociate(&s, downlink, n - STA_FCS, 1, 9) == STA_IDLE);
        assert(sta_reassociate(&s, downlink, n - STA_FCS, 11, 10) == STA_FOUND);
    }
    assert(s.channel == 11 && same(s.bssid, cfg.mac) && s.tx_epoch != epoch);
    assert(!s.aid && !personal_has_ptk(s.security) && s.reassociating);
    assert(sta_tick(&s, 10) == STA_SEND_REQUEST);
    size_t len = sta_request(&s, uplink);
    assert(len && uplink[0] == FC_AUTH && same(uplink + RA, cfg.mac));
    softap_receive(target, uplink, len, 0, 11000);
    n = next(target, 11000);
    assert(n && sta_receive(&s, downlink, n, 11) == STA_IDLE);
    assert(sta_tick(&s, 11) == STA_SEND_REQUEST);
    len = sta_request(&s, uplink);
    assert(len && uplink[0] == FC_REASSOC_REQ && same(uplink + HEADER + 4, lab.mac));
    softap_receive(target, uplink, len, 0, 12000);
    n = next(target, 12000);
    assert(n && downlink[0] == FC_REASSOC_RESP);
    downlink[0] = FC_ASSOC_RESP;
    assert(sta_receive(&s, downlink, n, 12) == STA_IDLE && s.phase == STA_ASSOCIATING);
    downlink[0] = FC_REASSOC_RESP;
    assert(sta_receive(&s, downlink, n, 12) == STA_HANDSHAKE);
    handshake_at(target, &s, true, 13000);
    assert(!s.reassociating && s.channel == 11 && s.ht.mcs);
    assert(sta_receive(&s, previous, old, 13) == STA_IDLE && !delivered.bytes);
    exchange(target, &s, 14000);
    sta_deinit(&s);
    softap_destroy(first);
    softap_destroy(target);
    puts(assisted ? "PASS  802.11v query, verified target and acknowledged acceptance between WPA2 APs" :
                    "PASS  WPA2 reassociation across BSSIDs rejects downgrade and exchanges traffic under new keys");
}

static void switch_channel(void)
{
    const uint8_t key[32] = {4, 6, 8};
    softap_config_t cfg = lab;
    cfg.pmk = key;
    cfg.wmm = cfg.ht20 = true;
    softap_t *ap = softap_create(&cfg);
    station_t s;
    join_as(ap, &s, phone, 1000, key, HT_PEER);
    handshake(ap, &s, true);
    s.scan_fallback = true;
    uint16_t aid = s.aid;
    unsigned epoch = softap_epoch(ap);
    size_t old = exchange(ap, &s, 8000);
    uint8_t replay[STA_MAX_TX];
    memcpy(replay, downlink, old);
    assert(!softap_switch_due(ap, 12, 0, 9000));
    assert(!softap_switch_due(ap, 6, 0, 9000));
    assert(!softap_switch_due(ap, 1, 0, 9000));
    for (unsigned i = 1; i <= 3; ++i) {
        int64_t now = i * SOFTAP_BEACON_US;
        assert(!softap_switch_due(ap, 1, 0, now));
        size_t n = next(ap, now);
        assert(n && downlink[0] == FC_BEACON);
        assert(sta_receive(&s, downlink, n, now / 1000) == STA_IDLE);
        assert(s.csa.target == 1 && !s.csa.quiet && s.csa.due_ms >= 409 && s.csa.due_ms <= 410);
        assert(sta_tick(&s, now / 1000) == STA_IDLE);
    }
    assert(softap_switch_due(ap, 1, 0, 409600) && !next(ap, 409600));
    assert(sta_tick(&s, 410) == STA_SWITCH_CHANNEL);
    assert(sta_switched(&s, true, 410) == STA_IDLE);
    softap_switched(ap, true);
    size_t n = next(ap, 410000);
    assert(n && downlink[0] == FC_BEACON && sta_receive(&s, downlink, n, 410) == STA_IDLE);
    assert(s.phase == STA_ASSOCIATED && s.channel == 1 && s.aid == aid && !s.csa.verify_ms);
    assert(softap_epoch(ap) == epoch && personal_ready(s.security));
    assert(sta_receive(&s, replay, old, 410) == STA_IDLE && !delivered.bytes);
    exchange(ap, &s, 411000);
    assert(!softap_switch_due(ap, 6, 1, 412000));
    softap_switched(ap, false);
    n = next(ap, 512000);
    assert(sta_receive(&s, downlink, n, 512) == STA_IDLE && !s.csa.target);
    sta_deinit(&s);
    softap_destroy(ap);
    puts("PASS  SoftAP CSA countdown retains AID and WPA2 bidirectional unicast and group traffic");
}

static unsigned reports, timeouts;

static void report(const uint8_t *data, size_t len)
{
    if (!data) {
        assert(!len);
        ++timeouts;
        return;
    }
    assert(len == 1 + 18 + 15 && data[0] == 1 && data[1] == 52 && data[2] == 16);
    assert(data[9] == 0x78 && data[12] == 0x89 && data[13] == 81 && data[14] == 11);
    assert(data[16] == 3 && data[17] == 1 && data[18] == 100);
    ++reports;
}

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
static void radio_measurements(bool pmf)
{
    const uint8_t key[32] = {10, 18, 42};
    softap_config_t cfg = lab;
    cfg.pmk = pmf ? key : NULL;
    cfg.pmf = pmf ? CEDAR_PMF_REQUIRED : CEDAR_PMF_OFF;
    cfg.wmm = cfg.ht20 = true;
    softap_t *ap = softap_create(&cfg);
    station_t s;
    cedarmac_measurement_t r;
    join_at(ap, &s, phone, 1000, cfg.pmk, HT_PEER, TX_CCK_1, USE_RRM | (pmf ? REQUIRE_PMF : 0));
    assert(s.rrm.capable && !s.rrm.supported);
    if (pmf) {
        assert(!softap_measure(ap, s.aid, CEDARMAC_MEASURE_LINK, 14, 4000));
        handshake(ap, &s, true);
    }
    assert(!softap_measurement(ap, s.aid, &r, 8000));
    assert(!softap_measure(ap, 0, CEDARMAC_MEASURE_LINK, 14, 8000));
    assert(!softap_measure(ap, s.aid, 0, 14, 8000));
    rx_phy_t phy = {.rssi = -54};
    const cedarmac_measure_type_t kinds[] = {
        CEDARMAC_MEASURE_LINK, CEDARMAC_MEASURE_PASSIVE, CEDARMAC_MEASURE_TABLE,
    };
    uint8_t token = 0;
    int64_t now = 9000;
    for (unsigned i = 0; i < 3; ++i) {
        assert(softap_measure(ap, s.aid, kinds[i], 14, now));
        assert(!softap_measure(ap, s.aid, CEDARMAC_MEASURE_TABLE, 14, now));
        assert(softap_measurement(ap, s.aid, &r, now) && r.status == CEDARMAC_MEASURE_PENDING);
        assert(r.token && r.token != token);
        token = r.token;
        size_t n = next(ap, now);
        assert(n && downlink[0] == FC_ACTION && !!(downlink[1] & PROTECTED) == pmf);
        assert(sta_receive_hw(&s, downlink, n, now / 1000, 0, phy) == STA_IDLE);
        assert(rrm_busy(&s.rrm));
        if (kinds[i] == CEDARMAC_MEASURE_PASSIVE) {
            sta_rrm_step(&s, now / 1000, true);
            assert(!up);
            for (unsigned b = 1; b <= 2; ++b) {
                int64_t t = b * SOFTAP_BEACON_US;
                n = next(ap, t);
                assert(n && downlink[0] == FC_BEACON);
                memcpy(downlink + HEADER, &t, sizeof(t));
                assert(sta_receive_hw(&s, downlink, n, t / 1000, 0, phy) == STA_IDLE);
            }
            now += 210000;
        }
        sta_rrm_step(&s, now / 1000, true);
        assert(up && !rrm_busy(&s.rrm) && !!(uplink[1] & PROTECTED) == pmf);
        softap_receive(ap, uplink, up, 0, now);
        up = 0;
        assert(softap_measurement(ap, s.aid, &r, now) && r.status == CEDARMAC_MEASURE_READY);
        assert(r.type == kinds[i] && r.token == token && r.rcpi == 112 && r.rsni == 255);
        if (i == 0) {
            assert(r.tx_power_dbm == 15 && r.margin_db == 42);
        } else {
            assert(r.channel == lab.channel && same(r.bssid, lab.mac));
            assert(r.duration_tu == (i == 1 ? 205 : 0));
            assert(r.parent_tsf == (int)i * SOFTAP_BEACON_US);
        }
        now += 1000;
    }
    size_t n = sta_null_data(&s, uplink, true);
    softap_receive(ap, uplink, n, 0, now);
    assert(softap_measure(ap, s.aid, CEDARMAC_MEASURE_LINK, 14, now));
    assert(!next(ap, now));
    n = next(ap, 3 * SOFTAP_BEACON_US);
    assert(n && sta_receive(&s, downlink, n, 308) == STA_IDLE && tim.unicast);
    assert(!next(ap, 310000));
    assert(softap_measurement(ap, s.aid, &r, now + 2000000) && r.status == CEDARMAC_MEASURE_TIMEOUT);
    n = next(ap, now + 2000000);
    assert(n && sta_receive(&s, downlink, n, now / 1000 + 2000) == STA_IDLE && !tim.unicast);
    assert(softap_measure(ap, s.aid, CEDARMAC_MEASURE_LINK, 14, now + 2000000));
    assert(!softap_switch_due(ap, 1, 3, now + 2000000));
    assert(!softap_measurement(ap, s.aid, &r, now + 2000001));
    sta_deinit(&s);
    softap_destroy(ap);
    puts(pmf ? "PASS  PMF-protected link, passive and table dialogs" :
               "PASS  Link and beacon dialogs, sleeping client TIM, timeout and channel change");
}
#endif

#ifdef CONFIG_CEDARMAC_MBO
static void preferences(void)
{
    softap_config_t cfg = lab;
    const uint8_t key[32] = {12, 34, 56};
    cfg.pmk = key;
    cfg.ht20 = cfg.wmm = true;
    softap_t *ap = softap_create(&cfg);
    assert(ap && !softap_set_mbo(ap, CEDARMAC_MBO_ACCEPT));
    softap_destroy(ap);
    cfg.pmf = CEDAR_PMF_REQUIRED;
    ap = softap_create(&cfg);
    assert(ap && softap_set_mbo(ap, CEDARMAC_MBO_ACCEPT));
    station_t s;
    mbo_config_t config = {0};
    assert(mbo_add(&config.channels, 81, 1, 1, 2));
    assert(mbo_add(&config.channels, 81, 11, 0, 1));
    mbo_profile = &config;
    join_at(ap, &s, phone, 1000, cfg.pmk, HT_PEER, TX_CCK_1, USE_RRM | USE_BTM | REQUIRE_PMF);
    mbo_profile = NULL;
    cedarmac_mbo_peer_t peer;
    assert(s.mbo.capable && !softap_get_mbo(ap, s.aid, &peer));
    handshake(ap, &s, true);
    assert(softap_get_mbo(ap, s.aid, &peer) && !peer.token && peer.cellular == 3);
    assert(peer.channels.reported == 0x802 && peer.channels.preference[1] == 1);
    assert(!sta_mbo_pending(&s));
    assert(softap_set_mbo(ap, CEDARMAC_MBO_DISALLOW_FULL));
    config.channels = (cedarmac_mbo_channels_t){0};
    assert(mbo_add(&config.channels, 81, 13, 255, 0));
    ++config.revision;
    assert(sta_mbo_pending(&s));
    s.rrm.queued = true;
    sta_mbo_step(&s);
    assert(!up && sta_mbo_pending(&s));
    s.rrm.queued = false;
    sta_mbo_step(&s);
    assert(up && !sta_mbo_pending(&s) && (uplink[1] & PROTECTED));
    softap_receive(ap, uplink, up, 0, 9000);
    up = 0;
    assert(softap_get_mbo(ap, s.aid, &peer) && peer.token == 1);
    assert(peer.channels.reported == 0x2000 && peer.channels.preference[13] == 255);
    config.channels = (cedarmac_mbo_channels_t){0};
    ++config.revision;
    sta_mbo_step(&s);
    assert(up && (uplink[1] & PROTECTED));
    softap_receive(ap, uplink, up, 0, 10000);
    up = 0;
    assert(softap_get_mbo(ap, s.aid, &peer) && peer.token == 2 && !peer.channels.reported);
    assert(softap_set_mbo(ap, CEDARMAC_MBO_DISABLED));
    assert(!softap_get_mbo(ap, s.aid, &peer));
    sta_deinit(&s);
    softap_destroy(ap);
    puts("PASS  MBO preferences at association, protected replacement and clearing during admission pause");
}
#endif

static void neighbor_reports(void)
{
    const uint8_t key[32] = {10, 18, 42};
    softap_config_t cfg = lab;
    cfg.pmk = key;
    cfg.wmm = cfg.ht20 = true;
    softap_t *ap = softap_create(&cfg);
    cedarmac_neighbor_t list[] = {
        {.bssid = {2, 1, 2, 3, 4, 11}, .bssid_info = 0x89345678, .channel = 11,
         .operating_class = 81, .phy_type = 7, .has_preference = true, .preference = 100},
        {.bssid = {2, 1, 2, 3, 4, 13}, .channel = 13, .operating_class = 81, .phy_type = 7},
    };
    assert(softap_set_neighbors(ap, list, 2));
    list[1] = list[0];
    assert(!softap_set_neighbors(ap, list, 2));
    memcpy(list[0].bssid, cfg.mac, 6);
    assert(!softap_set_neighbors(ap, list, 1));
    assert(!softap_set_neighbors(ap, NULL, 1));
    station_t s;
    join_at(ap, &s, phone, 1000, key, HT_PEER, TX_CCK_1, USE_RRM);
    s.rrm.report = report;
    assert(s.rrm.supported && !sta_rrm_request(&s, 2, false));
    handshake(ap, &s, true);
    s.scan_fallback = true;
    s.rrm.token = 255;
    assert(sta_rrm_request(&s, 10, false) && !sta_rrm_request(&s, 11, false));
    sta_rrm_step(&s, 12, false);
    assert(!up && s.rrm.queued);
    sta_rrm_step(&s, 13, true);
    assert(up == HEADER + 5u + s.ssid_len + STA_FCS && uplink[0] == FC_ACTION);
    assert(!memcmp(uplink + HEADER, (uint8_t[]){5, 4, 1, 0, s.ssid_len}, 5));
    assert(!memcmp(uplink + HEADER + 5, lab.ssid, s.ssid_len));
    uplink[HEADER + 5] ^= 1;
    softap_receive(ap, uplink, up, 0, 14000);
    uplink[HEADER + 5] ^= 1;
    softap_receive(ap, uplink, up - 1, 0, 14000);
    assert(!next(ap, 14000));
    softap_receive(ap, uplink, up, 0, 15000);
    up = 0;
    size_t n = next(ap, 15000);
    assert(n == HEADER + 3 + 18 + 15 + STA_FCS && downlink[0] == FC_ACTION);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned at = (unsigned[]){RA, TA, ADDR3, HEADER + 2}[i];
        downlink[at] ^= 2;
        assert(sta_receive(&s, downlink, n, 16) == STA_IDLE);
        downlink[at] ^= 2;
    }
    assert(sta_receive(&s, downlink, n - 1, 16) == STA_IDLE && s.rrm.pending && !reports);
    assert(sta_receive(&s, downlink, n, 17) == STA_IDLE && reports == 1);
    assert(sta_receive(&s, downlink, n, 18) == STA_IDLE && reports == 1);
    assert(!s.rrm.pending && s.rrm.channels == (1u << 11));
    assert(!sta_rrm_request(&s, 20, true));
    assert(sta_rrm_request(&s, 21, false));
    sta_rrm_step(&s, 22, true);
    assert(softap_set_neighbors(ap, NULL, 0));
    softap_receive(ap, uplink, up, 0, 23000);
    up = 0;
    assert(!next(ap, 23000));
    sta_rrm_step(&s, 1022, true);
    assert(timeouts == 1 && !s.rrm.pending && s.phase == STA_ASSOCIATED);
    assert(sta_rrm_request(&s, 1024, false));
    sta_deinit(&s);
    assert(timeouts == 2);
    softap_destroy(ap);
    puts("PASS  802.11k WPA2 reports match peer, SSID and token, filter channels and expire once");
}

static void mobility_domain(void)
{
    const uint8_t key[32] = {91, 4, 31};
    const uint8_t domain[] = {18, 52};
    softap_config_t cfg = lab;
    cfg.mobility_domain = domain;
    assert(!softap_create(&cfg));
    cfg.pmk = key;
    cfg.wmm = cfg.ht20 = true;
    for (unsigned mode = 0; mode < 3; ++mode) {
        cfg.mobility_domain = mode == 2 ? NULL : domain;
        softap_t *ap = softap_create(&cfg);
        assert(ap);
        station_t s;
        join_at(ap, &s, phone, 1000, key, HT_PEER, TX_CCK_1, mode ? USE_FT : 0);
        assert(personal_uses_ft(s.security) == (mode == 1));
        handshake(ap, &s, true);
        softap_client_t client;
        assert(softap_client(ap, s.aid, &client) && client.online);
        assert(client.ft == (mode == 1 ? CEDARMAC_FT_INITIAL : CEDARMAC_FT_NONE));
        exchange(ap, &s, 7000);
        sta_deinit(&s);
        softap_destroy(ap);
    }
    puts("PASS  FT-PSK initial mobility domain association, ordinary PSK clients and networks");
}

typedef enum {
    FT_VALID, FT_ASSISTED, FT_IDF_PAIR, FT_IDF_PMF, FT_NO_AUTH_IES, FT_NO_ASSOC_IES, FT_LATE
} ft_test_t;

static size_t idf_ft_pair(softap_t *target, size_t len, int64_t us)
{
    // ESP-IDF includes the original RSN body in addition to the
    // FT element carrying the PMKID. Leave the latter intact for hostap.
    const size_t fixed = HEADER + 10;
    ie_reader_t r = {uplink + fixed, len - fixed - STA_FCS};
    const uint8_t *ft;
    while ((ft = ie_next(&r)) && ft[0] != 48) {
    }
    assert(ft && (ft[1] == 38 || ft[1] == 42));
    bool pmf = ft[1] == 42;
    size_t size = pmf ? 28 : 22;
    assert(len + 2 * size <= sizeof(uplink));
    uint8_t *base = uplink + (ft - uplink);
    size_t remaining = len - (ft - uplink);
    memmove(base + size, base, remaining);
    base[1] = size - 2;
    len += size;
    if (pmf) {
        put16(base + 22, 0);
        memcpy(base + 24, base + size + 40, 4);
        base[27] ^= 1;
        softap_receive(target, uplink, len, 0, us);
        assert(!next(target, us));
        base[27] ^= 1;
    }

    // Different security parameters or a third element are ambiguous.
    // Neither should consume the pending authenticated transaction.
    uint16_t caps = le16(base + 20);
    put16(base + 20, caps ^ (1 << 7)); // Disagree on PMF.
    softap_receive(target, uplink, len, 0, us);
    assert(!next(target, us));
    put16(base + 20, caps | (1 << 11)); // SPP required cannot be discarded.
    softap_receive(target, uplink, len, 0, us);
    assert(!next(target, us));
    put16(base + 20, caps | (1 << 10)); // SPP capable as sent by ESP-IDF 6.1.1.
    base[19] ^= 1;
    softap_receive(target, uplink, len, 0, us);
    assert(!next(target, us));
    base[19] ^= 1;
    memmove(base + size, base, remaining + size);
    softap_receive(target, uplink, len + size, 0, us);
    assert(!next(target, us));
    memmove(base, base + size, remaining + size);
    return len;
}

static void complete_ft(station_t *s, softap_t *target, int64_t ms, ft_test_t test)
{
    assert(s->fast_transition && !personal_has_ptk(s->security));
    assert(sta_tick(s, ms) == STA_SEND_REQUEST);
    size_t len = sta_request(s, uplink);
    assert(len > HEADER + 6 + STA_FCS && uplink[0] == FC_AUTH && le16(uplink + HEADER) == 2);
    unsigned before = online;
    ++ms;
    softap_receive(target, uplink, len, 0, ms * 1000);
    size_t n = next(target, ms * 1000);
    assert(n > HEADER + 6 + STA_FCS && downlink[0] == FC_AUTH && !le16(downlink + HEADER + 4));
    assert(online == before);
    if (test == FT_VALID || test == FT_LATE) {
        // A lost MAC ACK can cause a retry after the station has
        // already received the first Authentication Response.
        uint8_t original[STA_MAX_TX];
        memcpy(original, downlink, n);
        uplink[1] |= RETRY;
        uplink[len - STA_FCS - 1] ^= 1;
        softap_receive(target, uplink, len, 0, ms * 1000 + 50);
        assert(!next(target, ms * 1000 + 50));
        uplink[len - STA_FCS - 1] ^= 1;
        softap_receive(target, uplink, len, 0, ms * 1000 + 100);
        assert(next(target, ms * 1000 + 100) == n);
        assert(!memcmp(original + HEADER, downlink + HEADER, n - HEADER - STA_FCS));
        uplink[1] &= ~RETRY;
        put16(uplink + SEQUENCE, 0x20);
        softap_receive(target, uplink, len, 0, ms * 1000 + 200);
        assert(next(target, ms * 1000 + 200) == n);
        assert(!memcmp(original + HEADER, downlink + HEADER, n - HEADER - STA_FCS));
    }
    downlink[HEADER] = 0;
    assert(sta_receive(s, downlink, n, ms) == STA_IDLE && s->phase == STA_AUTHENTICATING);
    downlink[HEADER] = 2;
    if (test == FT_NO_AUTH_IES) {
        assert(sta_receive(s, downlink, HEADER + 6 + STA_FCS, ms) == STA_KEY_FAILED);
        return;
    }
    assert(sta_receive(s, downlink, n, ms) == STA_IDLE && s->phase == STA_ASSOCIATING);
    assert(!personal_ready(s->security));
    assert(sta_tick(s, ms) == STA_SEND_REQUEST);
    len = sta_request(s, uplink);
    assert(len && uplink[0] == FC_REASSOC_REQ && same(uplink + HEADER + 4, s->previous_ap));
    ++ms;
    if (test == FT_IDF_PAIR || test == FT_IDF_PMF) {
        len = idf_ft_pair(target, len, ms * 1000);
    }
    if (test == FT_LATE) {
        ms += 1023;
        softap_tick(target, ms * 1000);
        assert(next(target, ms * 1000) && downlink[0] == FC_BEACON);
    }
    unsigned starts = auth_starts, ptks = pairwise_programs;
    softap_receive(target, uplink, len, 0, ms * 1000);
    n = next(target, ms * 1000);
    assert(n && downlink[0] == FC_REASSOC_RESP);
    if (test == FT_LATE) {
        assert(le16(downlink + HEADER + 2) && online == before && auth_starts == starts);
        assert(pairwise_programs == ptks);
        assert(sta_receive(s, downlink, n, ms) == STA_REJECTED);
        return;
    }
    assert(!le16(downlink + HEADER + 2) && online == before + 1);
    assert(auth_starts == starts + 1 && pairwise_programs == ptks + 1);
    if (test == FT_NO_ASSOC_IES) {
        assert(sta_receive(s, downlink, HEADER + 6 + STA_FCS, ms) == STA_KEY_FAILED);
        return;
    }
    // Lose the first response. A MAC retry must not open the port twice.
    uint8_t original[STA_MAX_TX];
    memcpy(original, downlink, n);
    uplink[1] |= RETRY;
    uplink[HEADER + 4] ^= 2;
    softap_receive(target, uplink, len, 0, ms * 1000);
    assert(!next(target, ms * 1000));
    uplink[HEADER + 4] ^= 2;
    softap_receive(target, uplink, len, 0, ms * 1000);
    assert(next(target, ms * 1000) == n && !memcmp(original, downlink, n - STA_FCS));
    uplink[1] &= ~RETRY;
    put16(uplink + SEQUENCE, 0x30);
    softap_receive(target, uplink, len, 0, ms * 1000 + 100);
    assert(next(target, ms * 1000 + 100) == n && !memcmp(original, downlink, n - STA_FCS));
    assert(online == before + 1 && auth_starts == starts + 1);
    assert(pairwise_programs == ptks + 1);
    assert(sta_receive(s, downlink, n, ms) == STA_CONNECTED);
    assert(personal_ready(s->security) && s->fast_transition && s->ht.mcs && !s->reassociating);
    softap_client_t client;
    assert(softap_client(target, s->aid, &client) && client.ft == CEDARMAC_FT_HANDOFF);
    assert(!up && !next(target, ms * 1000));
    uint32_t generation = s->tx_epoch;
    assert(sta_receive(s, downlink, n, ms) == STA_IDLE);
    assert(s->tx_epoch == generation && personal_ready(s->security));
    exchange(target, s, (ms + 1) * 1000);
}

static void visit(station_t *s, softap_t *target, uint8_t channel, int64_t ms, ft_test_t test)
{
    uint8_t from[6];
    memcpy(from, s->bssid, 6);
    uint32_t epoch = s->tx_epoch;
    size_t n = next(target, ms * 1000);
    assert(n && downlink[0] == FC_BEACON);
    assert(sta_reassociate(s, downlink, n - STA_FCS, channel, ms) == STA_FOUND);
    assert(same(s->previous_ap, from) && s->tx_epoch != epoch);
    complete_ft(s, target, ms, test);
}

static void ft_sae(bool h2e)
{
    const uint8_t domain[] = {18, 52};
    ap_ft_local_t *holder = NULL;
    softap_config_t cfg = lab;
    cfg.mobility_domain = domain;
    cfg.password = lab_password;
    cfg.pwe = h2e ? CEDAR_SAE_H2E : CEDAR_SAE_HUNT;
    cfg.pmf = CEDAR_PMF_REQUIRED;
    cfg.wmm = cfg.ht20 = true;
    assert(!softap_create(&cfg));
    cfg.ft_local = &holder;
    softap_t *first = softap_create(&cfg);
    assert(first && holder);
    station_t s;
    cedar_pmksa_t session = {0};
    sae_client(first, &s, h2e, false, &session, true);
    s.scan_fallback = true;
    softap_client_t client;
    assert(personal_uses_ft(s.security) && softap_client(first, s.aid, &client));
    assert(client.ft == CEDARMAC_FT_INITIAL && client.pmf);
    assert(!session.expires);
    cfg.channel = 11;
    ++cfg.mac[5];
    softap_t *target = softap_create(&cfg);
    assert(target);
    visit(&s, target, 11, 8, FT_VALID);
    assert(softap_client(target, s.aid, &client) && client.pmf);
    assert(personal_uses_pmf(s.security) && personal_uses_sae(s.security));
    visit(&s, first, lab.channel, 110, FT_VALID);
    visit(&s, target, 11, 220, FT_VALID);
    assert(!session.expires);
    // Simulate a stopped radio whose elapsed-time callbacks have not
    // run yet. Roaming does not renew the original SAE lifetime.
    size_t n = next(first, 350000);
    assert(n && downlink[0] == FC_BEACON);
    assert(sta_reassociate(&s, downlink, n - STA_FCS, lab.channel, 350) == STA_FOUND);
    assert(sta_tick(&s, 350) == STA_SEND_REQUEST);
    n = sta_request(&s, uplink);
    assert(n && uplink[0] == FC_AUTH);
    advance_sec += CEDAR_SAE_LIFETIME_S + 1;
    softap_receive(first, uplink, n, 0, 351000);
    advance_sec = 0;
    assert(next(first, 351000) && downlink[0] == FC_AUTH && le16(downlink + HEADER + 4) == 53);
    sta_deinit(&s);
    softap_destroy(first);
    softap_destroy(target);
    ap_ft_local_clear(&holder);
    assert(!holder);
}

static void fast_transition(ft_test_t test)
{
    const uint8_t key[32] = {91, 4, 31};
    const uint8_t domain[] = {18, 52}, other[] = {18, 53};
    softap_config_t cfg = lab;
    cfg.mobility_domain = domain;
    cfg.pmk = key;
    cfg.wmm = cfg.ht20 = true;
    cfg.pmf = test == FT_IDF_PMF ? CEDAR_PMF_OPTIONAL : CEDAR_PMF_OFF;
    softap_t *first = softap_create(&cfg);
    station_t s;
    unsigned options = USE_FT;
    if (test == FT_ASSISTED) {
        options |= USE_RRM | USE_BTM;
        assert(softap_set_neighbors(first, &destination, 1));
        assert(softap_set_btm(first, true));
    }
    join_at(first, &s, phone, 1000, key, HT_PEER, TX_CCK_1, options);
    assert(personal_uses_ft(s.security));
    handshake(first, &s, true);
    s.scan_fallback = true;
    uint32_t epoch = s.tx_epoch;
    cfg.channel = 11;
    cfg.mac[5]++;
    for (unsigned i = 0; i < 2; ++i) {
        cfg.mobility_domain = i ? other : NULL;
        softap_t *ineligible = softap_create(&cfg);
        size_t n = next(ineligible, 6000);
        assert(n && sta_reassociate(&s, downlink, n - STA_FCS, 11, 6) == STA_IDLE);
        assert(s.tx_epoch == epoch && personal_ready(s.security));
        softap_destroy(ineligible);
    }
    exchange(first, &s, 7000);
    unsigned first_slot = meta.key_slot;
    cfg.mobility_domain = domain;
    softap_t *target = softap_create(&cfg);
    if (test == FT_ASSISTED) {
        assisted_move(first, target, &s);
        assert(same(s.previous_ap, lab.mac) && s.tx_epoch != epoch);
        complete_ft(&s, target, 10, test);
    } else {
        visit(&s, target, 11, 8, test);
    }
    if (test == FT_VALID) {
        assert(same(s.bssid, cfg.mac));
        unsigned second_slot = meta.key_slot;
        visit(&s, first, lab.channel, 110, test);
        assert(same(s.bssid, lab.mac) && meta.key_slot != first_slot);
        visit(&s, target, 11, 220, test);
        assert(meta.key_slot != second_slot);
        puts("PASS  802.11r FT-PSK repeated handoffs and traffic without another EAPOL exchange");
        puts("PASS  Exact FT authentication and reassociation retries preserve replies and reject changed bodies");
    } else if (test == FT_ASSISTED) {
        assert(!s.rrm.channels && !s.rrm.supported && !s.btm.supported);
        assert(same(s.bssid, destination.bssid) && s.channel == destination.channel);
        puts("PASS  802.11k neighbor feeds an 802.11v query and acknowledged move using 802.11r FT-PSK");
    } else if (test == FT_IDF_PAIR || test == FT_IDF_PMF) {
        assert(same(s.bssid, destination.bssid));
        assert(personal_uses_pmf(s.security) == (test == FT_IDF_PMF));
        puts(test == FT_IDF_PMF ? "PASS  ESP-IDF FT reassociation retains matching PMF and group cipher" :
                                 "PASS  ESP-IDF FT reassociation rejects ambiguous RSN pairs");
    } else {
        assert(s.phase == STA_SCANNING && !s.fast_transition && !personal_has_ptk(s.security));
        assert(!personal_uses_ft(s.security) && !personal_ready(s.security) && !up);
    }
    sta_deinit(&s);
    softap_destroy(first);
    softap_destroy(target);
}

static void ft_departure(bool pmf)
{
    const uint8_t key[32] = {91, 4, 31}, domain[] = {18, 52};
    const uint8_t second[6] = {2, 1, 2, 3, 4, 99};
    softap_config_t cfg = lab;
    cfg.pmf = pmf ? CEDAR_PMF_OPTIONAL : CEDAR_PMF_OFF;
    cfg.mobility_domain = domain;
    cfg.pmk = key;
    cfg.wmm = cfg.ht20 = true;
    softap_t *first = softap_create(&cfg);
    station_t a, b;
    join_at(first, &a, phone, 1000, key, HT_PEER, TX_CCK_1, USE_FT);
    handshake_at(first, &a, true, 2000);
    exchange(first, &a, 3000);
    unsigned old_slot = meta.key_slot;
    leave(first, &a, 4000);
    sta_deinit(&a);
    join_at(first, &a, phone, 5000, key, HT_PEER, TX_CCK_1, USE_FT);
    handshake_at(first, &a, true, 6000);
    exchange(first, &a, 7000);
    assert(old_slot != meta.key_slot);
    puts("PASS  Empty WPA2 BSS renews GTK before an immediate reconnect");
    join_at(first, &b, second, 8000, key, HT_PEER, TX_CCK_1, USE_FT);
    handshake_at(first, &b, true, 9000);
    cfg.channel = 11;
    cfg.mac[5]++;
    softap_t *target = softap_create(&cfg);
    a.scan_fallback = b.scan_fallback = true;
    visit(&a, target, 11, 10, FT_VALID);
    visit(&b, target, 11, 115, FT_VALID);
    assert(personal_uses_pmf(a.security) == pmf && personal_uses_pmf(b.security) == pmf);
    check_renewal(target, &a, &b, 125000);
    assert(personal_uses_pmf(a.security) == pmf);
    sta_deinit(&a);
    sta_deinit(&b);
    softap_destroy(first);
    softap_destroy(target);
    puts(pmf ? "PASS  FT-PSK with PMF maintains protection through handoff and group key renewal" :
               "PASS  Departing FT client triggers protected group key update for remaining FT client");
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
static void dual_networks(void)
{
    const uint8_t other[] = {2, 1, 2, 3, 4, 9};
    softap_config_t first = lab, second = lab;
    first.pmk = (const uint8_t[32]){1, 3, 5};
    first.max_clients = 3;
    second.pmk = (const uint8_t[32]){2, 4, 6};
    second.max_clients = 2;
    second.dtim_period = 3;
    second.virtual_ap = true;
    second.mac[5]++;
    assert(!softap_create(&second) && wmac_partition_aps(2));
    softap_t *a = softap_create(&first), *b = softap_create(&second), *owner = NULL;
    assert(a && b && !softap_pair_start(a, b, 0)); // Same SSID.
    softap_destroy(b);
    second.ssid = "cedar-second";
    b = softap_create(&second);
    const int64_t start = 713, half = SOFTAP_BEACON_US / 2;
    assert(softap_pair_start(a, b, start));
    assert(softap_pair_next(a, b, &owner, start, downlink, &meta));
    assert(owner == a && downlink[0] == FC_BEACON && same(downlink + TA, first.mac));
    assert(softap_next_beacon(b) == start + half && softap_next_beacon(a) == start + 2 * half);
    station_t x, y;
    for (unsigned directed = 0; directed <= 1; ++directed) {
        assert(sta_init(&x, phone, first.ssid, first.channel));
        assert(sta_tick(&x, 0) == STA_TUNE);
        x.submit = send;
        x.scan_mode = directed ? STA_SCAN_DIRECTED : STA_SCAN_ACTIVE;
        assert(sta_probe(&x, 1));
        sta_deinit(&x);
        softap_receive(a, uplink, up, 0, 1000);
        softap_receive(b, uplink, up, 0, 1000);
        up = 0;
        if (!directed) {
            assert(softap_pair_next(a, b, &owner, 1000, downlink, &meta));
            assert(owner == b && downlink[0] == FC_PROBE_RESP && same(downlink + TA, second.mac));
            assert(le16(downlink + HEADER) == (uint16_t)(half + 1000 - start));
        }
        assert(softap_pair_next(a, b, &owner, 1000, downlink, &meta));
        assert(owner == a && downlink[0] == FC_PROBE_RESP && same(downlink + TA, first.mac));
        assert(!softap_pair_next(a, b, &owner, 1000, downlink, &meta));
    }
    join(a, &x, phone, 2000, first.pmk);
    handshake(a, &x, true);
    join_named(b, &y, other, 6000, second.pmk, LEGACY_PEER, TX_CCK_1, 0, second.ssid);
    handshake_at(b, &y, true, 9000);
    assert(x.aid == 1 && y.aid == 1);
    assert(same(x.bssid, first.mac) && same(y.bssid, second.mac));
    exchange(a, &x, 11000);
    exchange(b, &y, 12000);
    uint8_t eth[64] = {[12] = 8};
    memcpy(eth, first.mac, 6);
    memcpy(eth + 6, phone, 6);
    size_t len = sta_encapsulate(&x, eth, sizeof(eth), uplink);
    assert(len && !softap_receive(b, uplink, len, 0, 13000) && !delivered.bytes);
    assert(softap_receive(a, uplink, len, 0, 13000) == x.aid);
    check_packet(eth, sizeof(eth));
    memcpy(eth, other, 6);
    memcpy(eth + 6, first.mac, 6);
    assert(softap_ethernet(a, eth, sizeof(eth)) == SOFTAP_TX_DROPPED);
    assert(softap_ethernet(b, eth, sizeof(eth)) == SOFTAP_TX_DROPPED);
    for (unsigned i = 0; i < 4; ++i) {
        memcpy(eth, i % 2 ? other : phone, 6);
        memcpy(eth + 6, i % 2 ? second.mac : first.mac, 6);
        assert(softap_ethernet(i % 2 ? b : a, eth, sizeof(eth)) == SOFTAP_TX_QUEUED);
    }
    // A beacon wins over backlogged queues. Both streams then progress.
    size_t n = softap_pair_next(a, b, &owner, start + half, downlink, &meta);
    assert(owner == b && downlink[0] == FC_BEACON && n);
    assert(sta_receive(&y, downlink, n, (start + half) / 1000) == STA_IDLE);
    assert(tim.period == 3 && !tim.count);
    for (unsigned i = 0; i < 4; ++i) {
        assert(softap_pair_next(a, b, &owner, start + half + 100, downlink, &meta));
        assert(owner == (i % 2 ? b : a) && same(downlink + TA, i % 2 ? second.mac : first.mac));
        assert(meta.aid == 1 && meta.key_slot == WMAC_PAIRWISE_SLOT);
        softap_tx_complete(owner, &meta, 0, true);
    }
    int64_t late = start + 5 * half + 50;
    assert(softap_pair_next(a, b, &owner, late, downlink, &meta) && owner == a);
    n = softap_pair_next(a, b, &owner, late, downlink, &meta);
    assert(n && owner == b && sta_receive(&y, downlink, n, late / 1000) == STA_IDLE);
    assert(tim.period == 3 && tim.count == 1 && !softap_pair_next(a, b, &owner, late, downlink, &meta));
    assert(softap_next_beacon(a) == start + 6 * half && softap_next_beacon(b) == start + 7 * half);
    sta_deinit(&x);
    softap_destroy(a);
    exchange(b, &y, late + 1000);
    sta_deinit(&y);
    softap_destroy(b);
    assert(wmac_partition_aps(0));
    puts("PASS  Two SSIDs, staggered TSFs and DTIMs, directed probes, concurrent WPA2 AID 1 and fair TX");
}
#endif

int main(void)
{
    discovery();
    country();
    clients();
    admission();
    abandoned_joins();
    beacon_timing();
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    dual_networks();
#endif
    periodic_rotation(CEDAR_PMF_OFF);
    periodic_rotation(CEDAR_PMF_REQUIRED);
    security_change();
    rate_selection();
    ofdm();
    downlink_burst();
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    airtime_sharing();
    rate_limits();
#endif
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    large_ap();
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
    peer_stats();
#endif
    receive_fragments(false);
    receive_fragments(true);
#ifdef CONFIG_CEDARMAC_FRAGMENT
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    for (unsigned i = 0; i < 4; ++i) {
        send_fragments(i & 1, i & 2);
    }
    puts("PASS  Bidirectional fragmentation with legacy and QoS traffic on open and CCMP links");
    puts("PASS  Link teardown releases both partially reassembled packets before slot reuse");
#endif
    puts("PASS  Station and SoftAP reassemble full Ethernet frames in legacy and QoS mode");
#else
    puts("PASS  Station and SoftAP discard legacy and QoS fragments when reassembly is off");
#endif
    multimedia();
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    uapsd_negotiation();
    uapsd_delivery(false);
    uapsd_delivery(true);
    puts("PASS  Protected U-APSD periods, mixed TIM, PS-Poll, trigger retries and empty EOSP");
#endif
    ht_clients();
    ht40_clients();
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    ba_clients();
    ba_order();
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    tx_ba_clients();
#endif
    ht_aggregate();
#ifdef CONFIG_CEDARMAC_AP_MULTICAST_UNICAST
    multicast_clients(false);
#ifdef CONFIG_CEDARMAC_AP_RELAY
    multicast_clients(true);
#endif
#endif
    isolation(false, false);
    isolation(false, true);
#ifdef CONFIG_CEDARMAC_AP_RELAY
    isolation(true, false);
    isolation(true, true);
#endif
    secure();
#ifdef CONFIG_CEDARMAC_AP_WDS
    ap_wds(false, false);
    ap_wds(true, false);
    ap_wds(true, true);
    puts("PASS  SoftAP WDS full MTUs, management address, WPA2, source ownership and isolation");
#endif
    sae_ap();
    sae_floods();
    enhanced_open();
    pmf_policy();
    pmf_session();
    restarted_ap();
    forgotten_station();
    association_comeback();
    busy_handshake();
    shared_station();
    disconnect_members();
    switch_channel();
    reassociate(false);
    reassociate(true);
    sleeping_transition();
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    radio_measurements(false);
    radio_measurements(true);
#endif
#ifdef CONFIG_CEDARMAC_MBO
    preferences();
#endif
    neighbor_reports();
    mobility_domain();
    ft_sae(false);
    ft_sae(true);
    puts("PASS  FT-SAE across two local BSSes, required PMF, repeated encrypted handoffs and both SAE methods");
    fast_transition(FT_VALID);
    fast_transition(FT_ASSISTED);
    fast_transition(FT_IDF_PAIR);
    fast_transition(FT_IDF_PMF);
    ft_departure(false);
    ft_departure(true);
    fast_transition(FT_NO_AUTH_IES);
    fast_transition(FT_NO_ASSOC_IES);
    fast_transition(FT_LATE);
    puts("PASS  802.11r incomplete responses and late requests return to scanning without traffic keys");
}
