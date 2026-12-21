// SPDX-License-Identifier: MIT
#include "station.h"
#include "tx_control.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t local[6] = {2, 1, 2, 3, 4, 5};
static const uint8_t ap[6] = {2, 0xaa, 0xbb, 0xcc, 0xdd, 0xee};
static const uint8_t all[6] = {255, 255, 255, 255, 255, 255};
static const uint8_t elements[] = {0, 3, 'l', 'a', 'b', 3, 1, 6};

static void header(uint8_t *p, uint8_t type, const uint8_t addr[6])
{
    memset(p, 0, 36);
    p[0] = type;
    memcpy(p + 4, addr, 6);
    memcpy(p + 10, ap, 6);
    memcpy(p + 16, ap, 6);
}

static void beacon(uint8_t *p)
{
    header(p, 0x80, all);
    p[32] = 100;
    p[34] = 1;
    memcpy(p + 36, elements, sizeof(elements));
}

static void ignored(station_t *s, const uint8_t *p, size_t len)
{
    uint8_t before[sizeof(*s)];
    memcpy(before, s, sizeof(before));
    assert(sta_receive(s, p, len + STA_FCS, 12) == STA_IDLE);
    assert(!memcmp(before, s, sizeof(before)));
}

static uint8_t probe[128];
static size_t probe_len;

static bool capture_probe(const uint8_t *bytes, size_t len)
{
    assert(!probe_len && len <= sizeof(probe));
    memcpy(probe, bytes, len);
    probe_len = len;
    return true;
}

static bool busy(const uint8_t *bytes, size_t len)
{
    assert(len && bytes[0] == 0x40);
    return false;
}

static void scan(void)
{
    station_t s;
    assert(sta_init(&s, local, "lab", 0));
    s.submit = capture_probe;
    assert(sta_tick(&s, 0) == STA_TUNE && !sta_probe(&s, 0));
    assert(s.deadline_ms == 350 && !s.probe_sent && !probe_len);

    // Every preferred channel, including 12/13, is visited once per pass.
    for (unsigned first = 0; first <= STA_MAX_CHANNEL; ++first) {
        assert(sta_init(&s, local, "lab", first));
        s.scan_fallback = first != 0;
        s.scan_mode = STA_SCAN_ACTIVE;
        s.submit = capture_probe;
        assert(!sta_probe(&s, 0));
        for (unsigned pass = 0; pass < 2; ++pass) {
            unsigned seen = 0;
            for (unsigned i = 0; i < 11u + (first > 11); ++i) {
                int64_t now = s.deadline_ms;
                assert(sta_tick(&s, now) == STA_TUNE && !s.probe_sent);
                assert(i || s.channel == (first ? first : 1));
                assert(!(seen & (1u << s.channel)));
                seen |= 1u << s.channel;
                if (s.channel > 11) {
                    assert(s.channel == first && !sta_probe(&s, now));
                    assert(s.deadline_ms == now + 350 && !probe_len);
                    continue;
                }
                assert(sta_probe(&s, now) && s.probe_sent && !sta_probe(&s, now + 1));
                assert(s.deadline_ms == now + 120 && sta_tick(&s, now + 119) == STA_IDLE);
                const uint8_t tags[] = {0, 0, 1, 8, 0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36,
                                        3, 1, s.channel, 50, 4, 48, 72, 96, 108};
                assert(probe_len == 24 + sizeof(tags) + STA_FCS);
                assert(!memcmp(probe, "\x40\0\0\0", 4) && !memcmp(probe + 4, all, 6));
                assert(!memcmp(probe + 10, local, 6) && !memcmp(probe + 16, all, 6));
                assert(!probe[22] && !probe[23] && !memcmp(probe + 24, tags, sizeof(tags)));
                assert(!memcmp(probe + probe_len - STA_FCS, (uint8_t[STA_FCS]){0}, STA_FCS));
                probe_len = 0;
            }
        }
    }
    puts("PASS  Wildcard probes, one per active dwell, channel order and passive channels 12/13");

    const char name[] = "0123456789abcdef0123456789abcdef";
    assert(sta_init(&s, local, name, 6));
    s.scan_mode = STA_SCAN_DIRECTED;
    s.ht_enabled = s.allow_sgi = true;
    assert(sta_tick(&s, 0) == STA_TUNE && !sta_probe(&s, 0));
    s.submit = capture_probe;
    assert(sta_probe(&s, 0) && s.deadline_ms == 350);
    assert(!probe[24] && probe[25] == 32 && !memcmp(probe + 26, name, 32));
    assert(probe_len == 45 + 32 + HT_REQUEST_LEN + STA_FCS);
    assert(probe[77] == 45 && probe[78] == 26 && probe[79] == 0x2c);
    assert(probe[105] == 221 && probe[106] == 7);
    probe_len = 0;
    assert(sta_tick(&s, 350) == STA_TUNE && !s.probe_sent && !sta_probe(&s, 700));
    assert(sta_init(&s, local, "lab", 0));
    s.scan_mode = STA_SCAN_ACTIVE;
    s.submit = busy;
    assert(sta_tick(&s, 0) == STA_TUNE && !sta_probe(&s, 0));
    assert(!s.probe_sent && s.deadline_ms == 350);
    s.submit = capture_probe;
    s.retry_after_ms = 500;
    assert(sta_tick(&s, 350) == STA_TUNE && !sta_probe(&s, 350));
    assert(s.deadline_ms == 700 && !probe_len);
    puts("PASS  Maximum SSID directed probes, HT capabilities, fixed channel, busy queue and backoff");
}

static void probe_response(uint8_t *p)
{
    beacon(p);
    p[0] = 0x50;
    memcpy(p + 4, local, 6);
    memcpy(p + 44, "\1\1\x82", 3);
}

static sta_event_t sample(station_t *s, unsigned peer, int rssi, bool privacy)
{
    uint8_t f[48 + STA_FCS];
    beacon(f);
    f[15] = f[21] = peer;
    f[43] = s->channel;
    f[34] |= privacy ? 16 : 0;
    memcpy(f + 44, (uint8_t[]){1, 2, 0x82, 12}, 4);
    return sta_receive_hw(s, f, sizeof(f), s->deadline_ms - 1, 0, (rx_phy_t){.rssi = rssi});
}

static void ranked(void)
{
    sta_candidates_t set = {0};
    for (unsigned i = 1; i <= STA_MAX_CANDIDATES + 2; ++i) {
        sta_rank(&set, (uint8_t[]){2, 0, 0, 0, 0, i}, i, -70);
    }
    assert(set.count == STA_MAX_CANDIDATES && set.list[set.count - 1].channel == set.count);
    sta_rank(&set, (uint8_t[]){2, 0, 0, 0, 0, 5}, 5, -30);
    sta_rank(&set, (uint8_t[]){2, 0, 0, 0, 0, 5}, 5, -90);
    sta_rank(&set, (uint8_t[]){2, 0, 0, 0, 0, 12}, 12, -40);
    assert(set.count == STA_MAX_CANDIDATES && set.list[0].rssi == -30);
    assert(sta_next_candidate(&set) == 5 && sta_next_candidate(&set) == 12);
    for (unsigned i = 1; i < STA_MAX_CANDIDATES; ++i) {
        if (i != 5) {
            assert(sta_next_candidate(&set) == i);
        }
    }
    assert(!sta_next_candidate(&set) && !set.confirming && !set.count);
    puts("PASS  Ranked BSSIDs retain peak RSSI, keep stable ties and cap memory");

    station_t s;
    assert(sta_init(&s, local, "lab", 13));
    s.scan_fallback = s.strongest = true;
    sta_set_scan_sleep(&s, true);
    for (unsigned i = 0; i <= 11; ++i) {
        assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == (i ? i : 13));
        assert(sample(&s, 99, -10, true) == STA_IDLE);
        if (i == 0 || i == 5 || i == 11) {
            assert(sample(&s, s.channel, -70 + 3 * (int)i, false) == STA_IDLE);
        }
        assert(!sta_pass_complete(&s, s.deadline_ms));
    }
    assert(s.candidates.count == 3 && !s.candidates.confirming);
    assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == 11);
    assert(sample(&s, 51, -10, false) == STA_IDLE); // Different BSSID
    assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == 5);
    assert(sample(&s, 5, -40, true) == STA_PROTECTED); // Security changed
    assert(!sta_pass_complete(&s, s.deadline_ms));
    assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == 13);
    assert(!sta_pass_complete(&s, s.deadline_ms - 1) && sta_pass_complete(&s, s.deadline_ms));
    assert(sample(&s, 13, -70, false) == STA_FOUND);
    assert(s.bssid[5] == 13 && !s.candidates.count && !s.candidates.confirming);
    puts("PASS  Full pass, final-channel winner, vanished and incompatible APs, passive confirmation");

    assert(sta_init(&s, local, "lab", 6));
    s.strongest = true;
    s.scan_mode = STA_SCAN_DIRECTED;
    s.submit = capture_probe;
    sta_set_scan_sleep(&s, true);
    uint8_t f[80];
    probe_response(f);
    for (int i = 0; i < 2; ++i) {
        int64_t now = s.deadline_ms;
        assert(sta_tick(&s, now) == STA_TUNE && sta_probe(&s, now));
        probe_len = 0;
        assert(sta_receive(&s, f, 47 + STA_FCS, now + 1) == STA_IDLE);
        assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && !s.probe_sent);
        assert(sta_receive(&s, f, 47 + STA_FCS, s.deadline_ms - 1) == STA_IDLE);
        if (!i) {
            assert(sta_tick(&s, s.deadline_ms) == STA_IDLE && s.phase == STA_SCAN_WAIT);
            assert(!s.candidates.count && !s.candidates.confirming);
        }
    }
    assert(sta_probe(&s, s.deadline_ms - 300));
    probe_len = 0;
    assert(sta_receive(&s, f, 47 + STA_FCS, s.deadline_ms) == STA_IDLE);
    assert(sta_receive(&s, f, 47 + STA_FCS, s.deadline_ms - 1) == STA_FOUND);
    assert(s.joined_by_probe);
    puts("PASS  Ranked hidden AP needs two directed responses and honors scan backoff on timeout");
}

static void fast_retries(void)
{
    const uint8_t limits[] = {0, 1, 2, 255};
    for (unsigned i = 0; i < sizeof(limits); ++i) {
        station_t s;
        assert(sta_init(&s, local, "lab", 6));
        s.scan_fallback = true;
        s.failure_retry_cnt = limits[i];
        s.try_candidates = s.failure_retry_cnt != 0;
        assert(sta_tick(&s, 0) == STA_TUNE && s.channel == 6);
        assert(sample(&s, 2, -10, true) == STA_PROTECTED && !s.candidates.count);
        for (unsigned attempt = 0; attempt <= limits[i]; ++attempt) {
            if (attempt) {
                assert(s.confirm_pending && !s.channel);
                assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == 6);
                assert(sample(&s, 2, -10, false) == STA_IDLE);
                assert(sta_pass_complete(&s, s.deadline_ms)); // No fallback if the AP disappears.
            }
            assert(sample(&s, 1, -60, false) == STA_FOUND);
            assert(s.bssid[5] == 1 && s.retries_left == limits[i] - attempt);
            assert(sta_tick(&s, s.deadline_ms) == STA_SEND_REQUEST);
            sta_event_t result;
            do {
                result = sta_tick(&s, s.deadline_ms);
            } while (result == STA_SEND_REQUEST);
            assert(result == (attempt == limits[i] ? STA_NO_RESPONSE : STA_RETRY_JOIN));
        }
        assert(!s.confirm_pending && !s.candidates.count && !s.retries_left);
        sta_deinit(&s);
    }
    puts("PASS  Fast scan joins immediately and retries only the first compatible BSSID up to the configured limit");
}

static void retry_candidates(void)
{
    station_t s;
    for (unsigned limit = 0; limit <= 2; ++limit) {
        assert(sta_init(&s, local, "lab", 6));
        s.strongest = s.try_candidates = true;
        s.failure_retry_cnt = limit;
        assert(sta_tick(&s, 0) == STA_TUNE);
        assert(sample(&s, 2, -35, false) == STA_IDLE);
        assert(sample(&s, 1, -25, false) == STA_IDLE);
        for (unsigned peer = 1; peer <= 2; ++peer) {
            for (unsigned attempt = 0; attempt <= limit; ++attempt) {
                assert(!sta_pass_complete(&s, s.deadline_ms));
                assert(sta_tick(&s, s.deadline_ms) == STA_TUNE);
                assert(s.channel == 6 && s.candidates.list[0].bssid[5] == peer);
                assert(s.retries_left == limit - attempt);
                assert(sample(&s, 3 - peer, -10, false) == STA_IDLE);
                assert(sample(&s, peer, -40, false) == STA_FOUND);
                unsigned epoch = s.tx_epoch;
                assert(sta_tick(&s, s.deadline_ms) == STA_SEND_REQUEST);
                bool last = peer == 2 && attempt == limit;
                if (peer == 1) {
                    uint8_t reply[36] = {0};
                    header(reply, 0xb0, local);
                    reply[15] = reply[21] = peer;
                    reply[26] = 2;
                    reply[28] = 17;
                    int64_t now = s.deadline_ms - 1;
                    assert(sta_receive(&s, reply, 30 + STA_FCS, now) == STA_RETRY_JOIN);
                    assert(s.deadline_ms > now && sta_tick(&s, s.deadline_ms - 1) == STA_IDLE);
                } else {
                    sta_event_t result;
                    do {
                        result = sta_tick(&s, s.deadline_ms);
                    } while (result == STA_SEND_REQUEST);
                    assert(result == (last ? STA_NO_RESPONSE : STA_RETRY_JOIN));
                }
                assert(!s.channel && s.tx_epoch == epoch + 1 && s.confirm_pending == !last);
            }
        }
        assert(!s.candidates.count);
        sta_deinit(&s);
    }
    puts("PASS  Per-BSSID retries respect rejection delays, refresh offers and exhaust each AP once");
}

static void security_order(void)
{
    for (unsigned prefer = 0; prefer < 2; ++prefer) {
        station_t s;
        assert(sta_init(&s, local, "lab", 6));
        assert(sta_secure(&s, PERSONAL_WPA2, (uint8_t[32]){1}, capture_probe));
        assert(personal_set_sae(s.security, CEDAR_SAE_BOTH, (const uint8_t *)"test phrase", 11, NULL));
        s.strongest = s.try_candidates = true;
        s.sort_security = prefer;
        assert(sta_tick(&s, 0) == STA_TUNE);
        uint8_t f[69 + STA_FCS] = {0};
        beacon(f);
        f[34] |= 16;
        const uint8_t tags[] = {1,1,12, 48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,128,0};
        memcpy(f + 44, tags, sizeof(tags));
        for (unsigned peer = 1; peer <= 3; ++peer) {
            f[15] = f[21] = peer;
            f[66] = peer == 1 ? 2 : 8;
            int rssi = peer == 1 ? -20 : peer == 2 ? -60 : -40;
            assert(sta_receive_hw(&s, f, sizeof(f), 1, 0, (rx_phy_t){.rssi = rssi}) == STA_IDLE);
        }
        assert(s.candidates.count == 3 && s.candidates.list[2].bssid[5] == (prefer ? 1 : 2));
        assert(sta_tick(&s, s.deadline_ms) == STA_TUNE);
        assert(s.candidates.list[0].bssid[5] == (prefer ? 3 : 1));
        f[66] = 2;
        if (prefer) {
            assert(sta_receive(&s, f, sizeof(f), 351) == STA_INCOMPATIBLE);
            f[66] = 8;
        } else {
            f[15] = f[21] = 1;
        }
        assert(sta_receive(&s, f, sizeof(f), 352) == STA_FOUND);
        assert(personal_uses_sae(s.security) == (prefer != 0));
        sta_deinit(&s);
    }
    puts("PASS  Signal and security sorts choose different APs, resolve ties and recheck the selected suite");
}

static void ranked_wpa2(void)
{
    station_t s;
    assert(sta_init(&s, local, "lab", 6));
    assert(sta_secure(&s, PERSONAL_WPA2, (uint8_t[32]){1}, capture_probe));
    s.strongest = true;
    s.disable_11b = true;
    assert(sta_tick(&s, 0) == STA_TUNE);
    assert(sample(&s, 1, -10, false) == STA_IDLE && sample(&s, 2, -20, true) == STA_IDLE);
    uint8_t f[69 + STA_FCS];
    beacon(f);
    f[34] |= 16;
    const uint8_t tags[] = {1,1,12, 48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
    memcpy(f + 44, tags, sizeof(tags));
    f[67] = 0x40; // PMF required without the matching capability
    assert(sta_receive(&s, f, sizeof(f), 1) == STA_IDLE && !s.candidates.count);
    f[67] = 0xc0;
    assert(personal_set_pmf(s.security, CEDAR_PMF_OFF));
    assert(sta_receive(&s, f, sizeof(f), 1) == STA_IDLE && !s.candidates.count);
    assert(personal_set_pmf(s.security, CEDAR_PMF_REQUIRED));
    f[67] = 0;
    assert(sta_receive(&s, f, sizeof(f), 1) == STA_IDLE && !s.candidates.count);
    f[67] = 0xc0;
    f[46] = 2;
    assert(sta_receive(&s, f, sizeof(f), 2) == STA_IDLE && !s.candidates.count);
    f[46] = 12;
    assert(sta_receive(&s, f, sizeof(f), 3) == STA_IDLE && s.candidates.count == 1);
    assert(sta_tick(&s, 350) == STA_TUNE && s.candidates.confirming);
    assert(sta_receive(&s, f, sizeof(f), 351) == STA_FOUND && s.rate == TX_OFDM_6);
    assert(!personal_set_pmf(s.security, CEDAR_PMF_OFF));
    sta_deinit(&s);
    puts("PASS  Ranked WPA2 filters malformed offers and honors disabled and required PMF");
}

static void sae_join(bool h2e, bool mismatch)
{
    const uint8_t password[] = "test phrase";
    uint8_t f[STA_MAX_TX], request[STA_MAX_TX];
    station_t s;
    assert(sta_init(&s, local, "lab", 6));
    assert(sta_secure(&s, PERSONAL_WPA3, NULL, capture_probe));
    assert(!personal_set_pmf(s.security, CEDAR_PMF_OPTIONAL));
    assert(personal_set_sae(s.security, CEDAR_SAE_BOTH, password, sizeof(password) - 1, NULL));
    assert(sta_tick(&s, 0) == STA_TUNE);
    beacon(f);
    f[34] |= 16;
    const uint8_t tags[] = {1,1,12, 48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,128,0,
                            244,1,32};
    memcpy(f + 44, tags, sizeof(tags));
    size_t len = 44 + sizeof(tags) + STA_FCS - (h2e ? 0 : 3);
    assert(sta_receive(&s, f, len, 1) == STA_INCOMPATIBLE); // WPA2 only
    f[66] = 8;
    f[67] = 0;
    assert(sta_receive(&s, f, len, 1) == STA_INCOMPATIBLE); // SAE without PMF
    f[67] = 128;
    if (h2e) {
        f[71] = 33; // Inconsistent RSNXE length
        assert(sta_receive(&s, f, len, 1) == STA_INCOMPATIBLE);
        f[71] = 32;
    }
    assert(sta_receive(&s, f, len, 2) == STA_FOUND);
    assert(personal_uses_sae(s.security) && !personal_assoc_ie(s.security, f, sizeof(f)));
    assert(sta_tick(&s, 3) == STA_SEND_REQUEST);
    size_t n = sta_request(&s, request);
    assert(n == 30 + CEDAR_SAE_COMMIT_LEN + STA_FCS && request[24] == 3 && request[26] == 1);
    assert(request[28] == (h2e ? CEDAR_SAE_HASH : 0));
    header(f, 0xb0, local);
    f[26] = 2;
    ignored(&s, f, 30); // Open System
    f[24] = 3;
    ignored(&s, f, 30 + CEDAR_SAE_CONFIRM_LEN); // Premature confirmation
    cedar_sae_t *peer = cedar_sae_start(ap, local, s.ssid, s.ssid_len,
                                        password, sizeof(password) - 1 - mismatch, h2e);
    assert(peer && cedar_sae_commit(peer, request + 30, n - 30 - STA_FCS));
    n = cedar_sae_write(peer, 1, f + 24, sizeof(f) - 24);
    assert(sta_receive(&s, f, 24 + n + STA_FCS, 13) == STA_IDLE);
    assert(sta_tick(&s, 14) == STA_SEND_REQUEST);
    n = sta_request(&s, request);
    assert(n == 30 + CEDAR_SAE_CONFIRM_LEN + STA_FCS && request[26] == 2);
    assert(cedar_sae_confirm(peer, request + 30, n - 30 - STA_FCS) == !mismatch);
    n = cedar_sae_write(peer, 2, f + 24, sizeof(f) - 24);
    sta_event_t event = sta_receive(&s, f, 24 + n + STA_FCS, 15);
    if (mismatch) {
        assert(event == STA_KEY_FAILED && s.phase == STA_SCANNING);
        assert(!sta_request(&s, request) && !personal_has_ptk(s.security));
    } else {
        assert(event == STA_IDLE && s.phase == STA_ASSOCIATING);
        assert(sta_tick(&s, 16) == STA_SEND_REQUEST && sta_request(&s, request));
        assert(request[0] == 0 && !personal_has_ptk(s.security));
        n = personal_assoc_ie(s.security, f, sizeof(f));
        assert(n >= 22 && f[0] == 48 && f[19] == 8 && (f[20] & 192) == 192);
        assert(n == 2u + f[1] + (h2e ? 3 : 0));
        assert(!h2e || (f[n - 3] == 244 && (f[n - 1] & 32)));
    }
    cedar_sae_destroy(peer);
    sta_deinit(&s);
}

static void scan_sleep(void)
{
    static const unsigned gaps[] = {1000, 2000, 4000, 8000, 8000};
    for (unsigned first = 0; first <= STA_MAX_CHANNEL; ++first) {
        for (unsigned fixed = 0; fixed <= (first != 0); ++fixed) {
            for (unsigned mode = STA_SCAN_PASSIVE; mode <= STA_SCAN_DIRECTED; ++mode) {
                station_t s;
                assert(sta_init(&s, local, "lab", first));
                s.scan_fallback = first && !fixed;
                s.scan_mode = mode;
                s.submit = capture_probe;
                sta_set_scan_sleep(&s, true);
                int64_t now = (1LL << 32) - 100;
                for (unsigned pass = 0; pass < sizeof(gaps) / sizeof(*gaps); ++pass) {
                    unsigned visits = fixed ? 1 : 11 + (first > 11);
                    unsigned seen = 0;
                    for (unsigned i = 0; i < visits; ++i) {
                        assert(sta_tick(&s, now) == STA_TUNE && s.phase == STA_SCANNING);
                        assert(i || s.channel == (first ? first : 1));
                        assert(s.channel && (s.channel <= 11 || s.channel == first));
                        assert(!(seen & (1u << s.channel)));
                        seen |= 1u << s.channel;
                        bool active = mode != STA_SCAN_PASSIVE && s.channel <= 11;
                        assert(sta_probe(&s, now) == active);
                        probe_len = 0;
                        now += active && !fixed ? 120 : 350;
                        assert(sta_tick(&s, now - 1) == STA_IDLE && s.phase == STA_SCANNING);
                    }
                    assert(sta_tick(&s, now) == STA_IDLE && s.phase == STA_SCAN_WAIT);
                    assert(!s.channel && !s.probe_sent && !sta_probe(&s, now));
                    now += gaps[pass];
                    assert(s.deadline_ms == now && sta_tick(&s, now - 1) == STA_IDLE);
                    assert(s.phase == STA_SCAN_WAIT && s.deadline_ms == now);
                }
            }
        }
    }
    puts("PASS  Full scan windows on every channel plan, then 1/2/4/8 s capped backoff");
}

static void scan_recovery(void)
{
    station_t s;
    uint8_t p[64] = {0};
    assert(sta_init(&s, local, "lab", 6));
    s.scan_mode = STA_SCAN_DIRECTED;
    s.submit = capture_probe;
    sta_set_scan_sleep(&s, true);
    assert(sta_tick(&s, 0) == STA_TUNE && sta_probe(&s, 0));
    probe_len = 0;
    assert(sta_tick(&s, 350) == STA_IDLE && s.phase == STA_SCAN_WAIT);
    probe_response(p);
    assert(sta_receive(&s, p, 47 + STA_FCS, 351) == STA_IDLE);
    beacon(p);
    assert(sta_receive(&s, p, 44 + STA_FCS, 1350) == STA_IDLE);
    assert(sta_tick(&s, 1350) == STA_TUNE && sta_probe(&s, 1350));
    probe_len = 0;
    assert(sta_receive(&s, p, 44 + STA_FCS, 1351) == STA_FOUND);
    for (unsigned i = 0; i < 4; ++i) {
        assert(sta_tick(&s, s.deadline_ms) == STA_SEND_REQUEST);
    }
    assert(sta_tick(&s, 3351) == STA_NO_RESPONSE && s.phase == STA_SCAN_WAIT);
    assert(s.deadline_ms == 5351); // Finding an AP alone does not reset the delay.
    assert(sta_tick(&s, 5351) == STA_TUNE);
    assert(sta_receive(&s, p, 44 + STA_FCS, 5352) == STA_FOUND);
    assert(sta_tick(&s, 5352) == STA_SEND_REQUEST);
    header(p, 0xb0, local);
    p[26] = 2;
    assert(sta_receive(&s, p, 30 + STA_FCS, 5353) == STA_IDLE);
    assert(sta_tick(&s, 5353) == STA_SEND_REQUEST);
    header(p, 0x10, local);
    p[28] = 1;
    assert(sta_receive(&s, p, 30 + STA_FCS, 5354) == STA_CONNECTED);
    assert(s.phase == STA_ASSOCIATED && !s.scan_backoff_ms);
    int64_t now = s.deadline_ms;
    assert(sta_tick(&s, now) == STA_DISCONNECTED);
    assert(sta_tick(&s, now) == STA_TUNE && s.channel == 6);
    assert(sta_tick(&s, now + 350) == STA_IDLE && s.deadline_ms == now + 1350);
    sta_set_scan_sleep(&s, false);
    assert(sta_tick(&s, now + 351) == STA_TUNE && !s.scan_backoff_ms);
    assert(sta_tick(&s, now + 701) == STA_TUNE);
    puts("PASS  Late offers, silent AP, backoff reset on join, immediate reconnect and sleep cancellation");
}

static void rejection_wait(void)
{
    station_t s;
    uint8_t p[64] = {0};
    assert(sta_init(&s, local, "lab", 6));
    s.scan_mode = STA_SCAN_ACTIVE;
    s.submit = capture_probe;
    sta_set_scan_sleep(&s, true);
    assert(sta_tick(&s, 0) == STA_TUNE);
    beacon(p);
    assert(sta_receive(&s, p, 44 + STA_FCS, 1) == STA_FOUND);
    assert(sta_tick(&s, 1) == STA_SEND_REQUEST);
    header(p, 0xb0, local);
    p[26] = 2;
    p[28] = 13;
    assert(sta_receive(&s, p, 30 + STA_FCS, 2) == STA_REJECTED);
    assert(s.phase == STA_SCAN_WAIT && s.deadline_ms == 2002 && s.retry_after_ms == 2002);
    station_t awake = s;
    sta_set_scan_sleep(&awake, false);
    assert(sta_tick(&awake, 3) == STA_TUNE && !sta_probe(&awake, 3));
    beacon(p);
    assert(sta_receive(&awake, p, 44 + STA_FCS, 2001) == STA_IDLE);
    assert(sta_tick(&s, 2001) == STA_IDLE && sta_tick(&s, 2002) == STA_TUNE);
    assert(sta_probe(&s, 2002));
    probe_len = 0;
    puts("PASS  Disabling disconnected sleep preserves the rejection deadline");
}

static void probe_offers(void)
{
    uint8_t storage[128] = {0}, *p = storage + 1;
    station_t s;
    assert(sta_init(&s, local, "lab", 6));
    s.submit = capture_probe;
    s.scan_fallback = true;
    probe_response(p);
    assert(sta_tick(&s, 0) == STA_TUNE);
    ignored(&s, p, 47);
    s.scan_mode = STA_SCAN_ACTIVE;
    ignored(&s, p, 47); // No request on this channel.
    assert(sta_probe(&s, 0));
    probe_len = 0;
    for (size_t len = 0; len < 47; ++len) {
        ignored(&s, p, len);
    }
    const unsigned offsets[] = {1, 4, 10, 16, 22, 32, 34, 38, 43};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(*offsets); ++i) {
        unsigned at = offsets[i];
        uint8_t orig = p[at];
        p[at] = at == 32 ? 0 : orig ^ 1;
        ignored(&s, p, 47);
        p[at] = orig;
    }
    memcpy(p + 4, all, 6);
    ignored(&s, p, 47);
    probe_response(p);
    p[45] = 9;
    ignored(&s, p, 55);
    p[45] = 1;
    memcpy(p + 47, p + 44, 3);
    ignored(&s, p, 50); // duplicate supported rates
    p[44] = 50;
    ignored(&s, p, 47); // extended rates alone
    p[44] = 1;
    memcpy(p + 47, elements, sizeof(elements));
    ignored(&s, p, 47 + sizeof(elements)); // duplicate SSID
    p[41] = 200; // No primary channel in the response.
    ignored(&s, p, 47);
    p[47] = 61;
    p[48] = 22;
    p[49] = 7;
    ignored(&s, p, 71);
    p[49] = 6;
    station_t ht = s;
    assert(sta_receive(&ht, p, 71 + STA_FCS, 20) == STA_FOUND && ht.joined_by_probe);
    probe_response(p);
    p[34] |= 0x10;
    assert(sta_receive(&s, p, 47 + STA_FCS, 20) == STA_PROTECTED && s.probe_sent);
    p[34] = 1;
    assert(sta_receive(&s, p, 47 + STA_FCS, 120) == STA_IDLE);
    station_t next = s;
    assert(sta_tick(&next, 120) == STA_TUNE && next.channel == 7 && !next.probe_sent);
    assert(sta_probe(&next, 120));
    probe_len = 0;
    assert(sta_receive(&next, p, 47 + STA_FCS, 121) == STA_IDLE); // Previous channel.
    beacon(p);
    assert(sta_receive(&s, p, 44 + STA_FCS, 119) == STA_FOUND && !s.joined_by_probe);
    assert(!sta_probe(&s, 119));
    puts("PASS  Probe response identity, timing, channel, security and beacon fallback");
}

static unsigned reports;
static uint64_t synchronized;

static void timestamp(uint64_t value, int8_t rssi)
{
    (void)rssi;
    synchronized = value;
}

static void tim_report(sta_tim_t tim)
{
    assert(tim.interval_tu == 100 && tim.period == 2 && tim.unicast);
    ++reports;
}

static void hidden(void)
{
    station_t s;
    uint8_t p[128] = {0}, req[STA_MAX_TX];
    assert(sta_init(&s, local, "lab", 6));
    s.scan_mode = STA_SCAN_DIRECTED;
    s.submit = capture_probe;
    s.on_beacon = tim_report;
    s.sync_clock = timestamp;
    assert(sta_tick(&s, 0) == STA_TUNE && sta_probe(&s, 0));
    probe_len = 0;
    beacon(p);
    memset(p + 38, 0, 3);
    ignored(&s, p, 44);
    probe_response(p);
    memset(p + 38, 0, 3);
    ignored(&s, p, 47);
    probe_response(p);
    assert(sta_receive(&s, p, 47 + STA_FCS, 13) == STA_FOUND && s.joined_by_probe);
    assert(!s.probe_sent && sta_tick(&s, 13) == STA_SEND_REQUEST);
    header(p, 0xb0, local);
    p[26] = 2;
    assert(sta_receive(&s, p, 30 + STA_FCS, 14) == STA_IDLE);
    assert(sta_tick(&s, 14) == STA_SEND_REQUEST);
    assert(sta_request(&s, req) == 53 && !memcmp(req + 28, elements, 5));
    header(p, 0x10, local);
    p[28] = 1;
    assert(sta_receive(&s, p, 30 + STA_FCS, 15) == STA_CONNECTED && s.aid == 1);
    probe_response(p);
    ignored(&s, p, 47); // A response cannot refresh a link or schedule sleep.
    beacon(p);
    p[38] = 'x';
    ignored(&s, p, 44);
    memset(p + 38, 0, 3);
    memcpy(p + 44, "\5\4\0\2\0\2", 6);
    memcpy(p + 24, "\1\2\3\4\5\6\7\10", 8);
    p[11] ^= 1;
    p[17] ^= 1;
    ignored(&s, p, 50);
    p[11] ^= 1;
    p[17] ^= 1;
    station_t wildcard = s;
    wildcard.scan_mode = STA_SCAN_ACTIVE;
    ignored(&wildcard, p, 50);
    assert(!reports && !sta_probe(&s, 20));
    assert(!synchronized);
    assert(sta_receive(&s, p, 50 + STA_FCS, 5000) == STA_IDLE && reports == 1);
    assert(synchronized == UINT64_C(0x0807060504030201));
    p[37] = 0;
    memmove(p + 38, p + 41, 9);
    assert(sta_receive(&s, p, 47 + STA_FCS, 12000) == STA_IDLE && reports == 2);
    assert(s.deadline_ms == 12000 + STA_LINK_TIMEOUT_MS);
    assert(sta_tick(&s, s.deadline_ms) == STA_DISCONNECTED && !s.joined_by_probe);
    assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && sta_probe(&s, 22000));
    probe_len = 0;
    assert(sta_receive(&s, p, 47 + STA_FCS, 22001) == STA_IDLE);
    puts("PASS  Hidden SSID join, BSSID-bound blank beacons, TIM delivery and reconnect");
}

static void scan_retry(void)
{
    station_t s;
    uint8_t p[64] = {0};
    assert(sta_init(&s, local, "lab", 6));
    s.scan_mode = STA_SCAN_ACTIVE;
    s.scan_fallback = true;
    s.submit = capture_probe;
    assert(sta_tick(&s, 0) == STA_TUNE && sta_probe(&s, 0));
    probe_len = 0;
    probe_response(p);
    assert(sta_receive(&s, p, 47 + STA_FCS, 5) == STA_FOUND);
    for (unsigned i = 0; i < 4; ++i) {
        assert(sta_tick(&s, s.deadline_ms) == STA_SEND_REQUEST);
    }
    int64_t now = s.deadline_ms;
    assert(sta_tick(&s, now) == STA_NO_RESPONSE);
    assert(!s.channel && !s.probe_sent && !s.joined_by_probe && !sta_probe(&s, now));
    assert(sta_receive(&s, p, 47 + STA_FCS, now) == STA_IDLE);
    beacon(p);
    assert(sta_receive(&s, p, 44 + STA_FCS, now) == STA_IDLE);
    assert(sta_tick(&s, now) == STA_TUNE && s.channel == 6);
    assert(sta_probe(&s, now));
    probe_len = 0;
    probe_response(p);
    assert(sta_receive(&s, p, 47 + STA_FCS, now + 1) == STA_FOUND && s.joined_by_probe);
    assert(!s.attempts && sta_tick(&s, now + 1) == STA_SEND_REQUEST && s.attempts == 1);
    puts("PASS  Authentication timeout discards stale offers and probes the last channel again");
}

#ifdef CONFIG_CEDARMAC_MBO
static void mbo_offers(void)
{
    station_t s;
    mbo_config_t cfg = {0};
    uint8_t frame[96] = {0};
    assert(sta_init(&s, local, "lab", 6));
    s.mbo.config = &cfg;
    s.scan_mode = STA_SCAN_ACTIVE;
    s.submit = capture_probe;
    assert(sta_tick(&s, 0) == STA_TUNE);
    probe_len = 0;
    assert(sta_probe(&s, 1) && probe_len >= MBO_PROBE_LEN + STA_FCS);
    assert(mbo_ie(probe + probe_len - STA_FCS - MBO_PROBE_LEN));
    probe_len = 0;
    beacon(frame);
    size_t end = 36 + sizeof(elements);
    memcpy(frame + end, (uint8_t[]){1, 1, 0x82}, 3);
    end += 3;
    size_t len = end + mbo_ap(frame + end, CEDARMAC_MBO_DISALLOW_FULL);
    ignored(&s, frame, len);
    len = end + mbo_ap(frame + end, CEDARMAC_MBO_ACCEPT);
    memcpy(cfg.blocked_bssid, ap, 6);
    cfg.blocked_until_ms = 15;
    ignored(&s, frame, len);
    assert(sta_tick(&s, 15) == STA_IDLE && !cfg.blocked_until_ms);
    assert(sta_receive(&s, frame, len + STA_FCS, 16) == STA_FOUND && s.mbo.capable);
    sta_deinit(&s);
    puts("PASS  MBO directed admission, temporary retry delay and automatic expiry");
}
#endif

static void offers(void)
{
    station_t s;
    uint8_t frame[320] = {0};
    assert(!sta_init(&s, all, "lab", 6));
    assert(!sta_init(&s, (const uint8_t[6]){0}, "lab", 6));
    assert(!sta_init(&s, local, NULL, 6));
    assert(sta_init(&s, local, "lab", 6));
    beacon(frame);
    ignored(&s, frame, 44); // no channel tuned yet
    assert(sta_tick(&s, 0) == STA_TUNE);
    memcpy(frame + 10, local, 6);
    memcpy(frame + 16, local, 6);
    ignored(&s, frame, 44);
    beacon(frame);
    const uint8_t bad[][12] = {
        {0, 3, 'l', 'a', 'b'}, {3, 1, 6}, {61, 1, 6}, {48, 0, 48, 0},
        {244, 0, 244, 0}, {221, 4, 0, 80, 242, 1, 221, 4, 0, 80, 242, 1},
    };
    const unsigned sizes[] = {5, 3, 3, 4, 4, 12};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        memcpy(frame + 44, bad[i], sizes[i]);
        ignored(&s, frame, 44 + sizes[i]);
    }
    frame[44] = 61;
    frame[45] = 22;
    frame[46] = 7;
    ignored(&s, frame, 68);
    frame[44] = 202; // Unknown, well-formed tags are legal.
    frame[45] = 255;
    for (unsigned i = 1; i < 257; ++i) {
        ignored(&s, frame, 44 + i);
    }
    assert(sta_receive(&s, frame, 44 + 257 + STA_FCS, 20) == STA_FOUND);
    assert(s.phase == STA_AUTHENTICATING && !s.attempts && s.beacon_interval_tu == 100);
    puts("PASS  Beacon element boundaries, duplicate security and channel tags, valid unknown tags");
}

static void responses(void)
{
    station_t s;
    uint8_t request[STA_MAX_TX];
    uint8_t storage[321] = {0};
    uint8_t *p = storage + 1;
    assert(sta_init(&s, local, "lab", 6) && sta_tick(&s, 0) == STA_TUNE);
    assert(s.listen_interval == 10);
    s.listen_interval = 0x102;
    s.try_candidates = true;
    s.failure_retry_cnt = 2;
    beacon(p);
    assert(sta_receive(&s, p, 44 + STA_FCS, 1) == STA_FOUND);
    assert(s.candidates.count == 1 && s.retries_left == 2);
    header(p, 0xb0, local);
    p[26] = 2;
    ignored(&s, p, 30); // request not sent
    assert(sta_tick(&s, 1) == STA_SEND_REQUEST);
    p[26] = 1;
    ignored(&s, p, 30);
    p[26] = 2;
    p[24] = 1;
    ignored(&s, p, 30);
    p[24] = 0;
    ignored(&s, p, 31);
    p[0] = 0x10;
    ignored(&s, p, 30); // wrong association phase
    p[0] = 0xb0;
    assert(sta_receive(&s, p, 30 + STA_FCS, 12) == STA_IDLE && s.phase == STA_ASSOCIATING);
    header(p, 0x10, local);
    p[28] = 0xd7;
    p[29] = 0xc7;
    ignored(&s, p, 30);
    assert(sta_tick(&s, 12) == STA_SEND_REQUEST);
    assert(sta_request(&s, request) == 53 && request[26] == 2 && request[27] == 1);
    station_t invalid = s;
    invalid.listen_interval = 0;
    assert(!sta_request(&invalid, request));
    const unsigned offsets[] = {4, 10, 16, 22};
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        p[offsets[i]] ^= 1;
        ignored(&s, p, 30);
        p[offsets[i]] ^= 1;
    }
    const uint8_t flags[] = {1, 2, 4, 64, 128};
    for (unsigned i = 0; i < sizeof(flags); ++i) {
        p[1] = flags[i];
        ignored(&s, p, 30);
    }
    p[1] = 0;
    memcpy(p + 30, "\0\3foo", 5);
    ignored(&s, p, 35);
    p[30] = 201;
    p[31] = 255;
    for (unsigned i = 1; i < 257; ++i) {
        ignored(&s, p, 30 + i);
    }
    assert(sta_receive(&s, p, 30 + 257 + STA_FCS, 20) == STA_CONNECTED);
    assert(s.aid == 2007 && !s.attempts);
    assert(!s.candidates.count && !s.retries_left);
    ignored(&s, p, 30);
    header(p, 0xc0, all);
    p[24] = 7;
    p[10] ^= 1;
    ignored(&s, p, 26);
    p[10] ^= 1;
    assert(sta_receive(&s, p, 26 + STA_FCS, 30) == STA_DISCONNECTED);
    assert(s.reason == 7 && !s.aid && !s.beacon_interval_tu && s.tx_epoch == 1);
    assert(sta_tick(&s, 30) == STA_TUNE);
    beacon(p);
    assert(sta_receive(&s, p, 44 + STA_FCS, 31) == STA_FOUND);
    assert(!s.reason && sta_tick(&s, 31) == STA_SEND_REQUEST);
    header(p, 0xb0, local);
    p[26] = 2;
    assert(sta_receive(&s, p, 30 + STA_FCS, 32) == STA_IDLE);
    assert(sta_tick(&s, 32) == STA_SEND_REQUEST);
    assert(sta_request(&s, request) == 53 && request[26] == 2 && request[27] == 1);
    puts("PASS  Association and reconnect advertise the same little-endian listen interval");
    puts("PASS  Join phase ordering, responder identity, truncated replies and fresh reconnect state");
}

static void ofdm(void)
{
    station_t s;
    assert(sta_init(&s, local, "lab", 6));
    s.disable_11b = true;
    assert(sta_tick(&s, 0) == STA_TUNE);
    uint8_t p[64];
    beacon(p);
    size_t n = 36 + sizeof(elements);
    assert(sta_receive(&s, p, n + STA_FCS, 1) == STA_INCOMPATIBLE);
    const uint8_t cck[] = {1, 4, 0x82, 0x84, 0x8b, 0x96};
    memcpy(p + n, cck, sizeof(cck));
    n += sizeof(cck);
    assert(sta_receive(&s, p, n + STA_FCS, 2) == STA_INCOMPATIBLE);
    assert(s.phase == STA_SCANNING && !s.supported_rates);
    const uint8_t mixed[] = {50, 4, 12, 18, 24, 48};
    memcpy(p + n, mixed, sizeof(mixed));
    n += sizeof(mixed);
    assert(sta_receive(&s, p, n + STA_FCS, 3) == STA_FOUND);
    assert(s.rate == TX_OFDM_6 && !(s.supported_rates & ~TX_OFDM_MASK));
    tx_rates_t rates = tx_select_rates(s.supported_rates, s.rate);
    for (unsigned i = 0; i <= TX_RETRY_LIMIT; ++i) {
        assert((1u << rates.rate[i]) & TX_OFDM_MASK);
    }
    // A newly selected AP can require a different OFDM basic rate.
    assert(sta_tick(&s, 3) == STA_SEND_REQUEST);
    header(p, 0xb0, local);
    p[26] = 2;
    p[28] = 1;
    assert(sta_receive(&s, p, 30 + STA_FCS, 4) == STA_REJECTED);
    assert(s.disable_11b && s.rate == TX_OFDM_6 && !s.supported_rates);
    assert(sta_tick(&s, s.retry_after_ms) == STA_TUNE);
    beacon(p);
    memcpy(p + n - sizeof(mixed) - sizeof(cck), cck, sizeof(cck));
    memcpy(p + n - sizeof(mixed), mixed, sizeof(mixed));
    p[n - 2] |= 0x80;
    assert(sta_receive(&s, p, n + STA_FCS, s.retry_after_ms + 1) == STA_FOUND);
    assert(tx_half_mbps(s.rate) == 24);
    sta_deinit(&s);
    puts("PASS  Station excludes 11b-only offers and retries, preserving OFDM basic rates on rejoin");
}

static station_t active_link(void)
{
    station_t s;
    assert(sta_init(&s, local, "lab", 6));
    s.scan_fallback = true;
    assert(sta_tick(&s, 0) == STA_TUNE);
    s.phase = STA_ASSOCIATED;
    s.beacon_interval_tu = 100;
    s.deadline_ms = 10000;
    s.tx_epoch = 11;
    s.aid = 9;
    memcpy(s.bssid, ap, 6);
    return s;
}

static void switches(void)
{
    station_t s = active_link();
    uint8_t buf[72], *p = buf + 1;
    beacon(p);
    memcpy(p + 44, (uint8_t[]){37, 3, 0, 1, 3, 60, 4, 0, 81, 1, 3}, 11);
    p[25] = 16; // 4096 us into the current interval
    assert(sta_receive(&s, p, 55 + STA_FCS, 1000) == STA_IDLE);
    assert(s.csa.target == 1 && s.csa.due_ms == 1304 && !sta_tx_paused(&s, 1303));
    assert(sta_receive(&s, p, 55 + STA_FCS, 1009) == STA_IDLE && s.csa.due_ms == 1304);
    p[46] = 1;
    assert(sta_receive(&s, p, 49 + STA_FCS, 1020) == STA_IDLE && sta_tx_paused(&s, 1020));
    p[46] = 0;
    p[48] = 1;
    assert(sta_receive(&s, p, 49 + STA_FCS, 1100) == STA_IDLE && sta_tx_paused(&s, 1100));
    assert(sta_tick(&s, 1198) == STA_IDLE && sta_tick(&s, 1199) == STA_SWITCH_CHANNEL);
    assert(s.channel == 6 && s.csa.target == 1);
    s.ht.secondary = 1;
    s.ht.short40 = true;
    assert(sta_switched(&s, true, 1199) == STA_IDLE && s.channel == 1);
    assert(!s.ht.secondary && !s.ht.short40 && s.aid == 9 && s.tx_epoch == 11);
    assert(sta_tx_paused(&s, 1200));
    assert(sta_receive(&s, p, 44 + STA_FCS, 1201) == STA_IDLE && s.csa.verify_ms);
    assert(sta_receive(&s, p, 41 + STA_FCS, 1202) == STA_IDLE && s.csa.verify_ms);
    p[43] = 1;
    assert(sta_receive(&s, p, 44 + STA_FCS, 1203) == STA_IDLE && !s.csa.verify_ms);
    assert(!sta_tx_paused(&s, 1203) && s.phase == STA_ASSOCIATED && s.deadline_ms == 11203);
    puts("PASS  CSA countdown, quiet mode, primary confirmation and preservation of association state");

    s = active_link();
    header(p, 0xd0, local);
    memcpy(p + 24, (uint8_t[]){0, 4, 37, 3, 1, 11, 0}, 7);
    for (unsigned n = 24; n < 31; ++n) {
        ignored(&s, p, n);
    }
    for (unsigned i = 4; i < 22; ++i) {
        p[i] ^= 1;
        ignored(&s, p, 31);
        p[i] ^= 1;
    }
    p[29] = 13;
    ignored(&s, p, 31);
    s.configured_channel = 13;
    assert(sta_receive(&s, p, 31 + STA_FCS, 21) == STA_IDLE && sta_tx_paused(&s, 21));
    assert(sta_tick(&s, 21) == STA_SWITCH_CHANNEL && s.csa.target == 13);
    assert(sta_switched(&s, true, 21) == STA_IDLE && s.channel == 13);
    assert(sta_tick(&s, 521) == STA_DISCONNECTED && !s.csa.verify_ms);
    assert(sta_tick(&s, 521) == STA_TUNE && s.channel == 13);
    s = active_link();
    header(p, 0xd0, all);
    memcpy(p + 24, (uint8_t[]){4, 4, 0, 81, 11, 1}, 6);
    assert(sta_receive(&s, p, 30 + STA_FCS, 200) == STA_IDLE);
    assert(!sta_tx_paused(&s, 302) && sta_tx_paused(&s, 303));
    assert(sta_tick(&s, 303) == STA_SWITCH_CHANNEL && s.csa.target == 11);
    assert(sta_switched(&s, false, 303) == STA_DISCONNECTED && !s.csa.target);
    puts("PASS  Unicast and broadcast action switches, missing target, failed retune and explicit channel 13");

    s = active_link();
    beacon(p);
    const uint8_t bad[][11] = {
        {37,3,2,1,1}, {37,3,1,0,1}, {37,3,1,14,1}, {37,3,1,6,1},
        {60,4,1,115,1,1}, {60,4,1,84,4,1}, {60,4,1,83,10,1},
        {37,3,1,1,1,37,3,1,1,1}, {37,3,1,1,1,60,4,1,81,11,1},
        {37,3,1,1,1,62,1,3}, {37,3,1,1,1,62,1,2},
    };
    const size_t sizes[] = {5,5,5,5,6,6,6,10,11,8,8};
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(*sizes); ++i) {
        memcpy(p + 44, bad[i], sizes[i]);
        assert(sta_receive(&s, p, 44 + sizes[i] + STA_FCS, 200) == STA_IDLE && !s.csa.target);
    }
    memcpy(p + 44, (uint8_t[]){60,4,1,81,1,1}, 6);
    s.scan_fallback = false;
    assert(sta_receive(&s, p, 50 + STA_FCS, 300) == STA_IDLE && !s.csa.target);
    assert(sta_share_channel(&s, 6));
    assert(sta_receive(&s, p, 50 + STA_FCS, 400) == STA_IDLE && !s.csa.target);
    s = active_link();
    assert(sta_receive(&s, p, 50 + STA_FCS, 500) == STA_IDLE && s.csa.target == 1);
    puts("PASS  CSA rejects malformed and conflicting offers, unsupported channels and APSTA moves");
}

static void shared_radio(void)
{
    for (uint8_t channel = 1; channel <= STA_SCAN_CHANNELS; ++channel) {
        station_t s;
        assert(sta_init(&s, local, "lab", 13));
        s.scan_fallback = s.allow_ht40 = s.scan_sleep = true;
        assert(!sta_share_channel(&s, 0) && !sta_share_channel(&s, 12));
        assert(sta_share_channel(&s, channel));
        assert(!s.scan_fallback && !s.allow_ht40 && !s.scan_sleep);
        for (unsigned dwell = 0; dwell < 30; ++dwell) {
            assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == channel);
        }
        assert(!sta_share_channel(&s, channel == 1 ? 2 : 1));

        // Follow the first join, including when the next scan dwell was
        // already scheduled on a different channel. Drop the uplink twice.
        assert(sta_init(&s, local, "lab", 0));
        for (unsigned i = 0; i < channel; ++i) {
            assert(sta_tick(&s, s.deadline_ms) == STA_TUNE);
        }
        assert(s.channel == channel && s.next_channel != channel);
        s.phase = STA_ASSOCIATED;
        s.ht.secondary = 1;
        assert(!sta_share_channel(&s, channel));
        s.ht.secondary = 0;
        for (unsigned cycle = 0; cycle < 2; ++cycle) {
            s.phase = STA_ASSOCIATED;
            assert(sta_share_channel(&s, channel));
            assert(sta_tick(&s, s.deadline_ms) == STA_DISCONNECTED);
            assert(sta_tick(&s, s.deadline_ms) == STA_TUNE);
            assert(s.channel == channel && s.next_channel == channel);
        }
    }
    puts("PASS  AP/STA fixed startup and reconnect stay on the same primary for channels 1-11");
}

int main(void)
{
    shared_radio();
    switches();
    ofdm();
    scan();
    ranked();
    ranked_wpa2();
    fast_retries();
    retry_candidates();
    security_order();
    for (int h2e = 0; h2e <= 1; ++h2e) {
        sae_join(h2e, false);
        sae_join(h2e, true);
    }
    puts("PASS  WPA3 station requires SAE and PMF, verifies confirmation before association and rejects mismatches");
    scan_sleep();
    scan_recovery();
    rejection_wait();
    probe_offers();
    hidden();
    scan_retry();
#ifdef CONFIG_CEDARMAC_MBO
    mbo_offers();
#endif
    offers();
    responses();
}
