// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "private.h"
#include "crypto/aes_wrap.h"
#include "station.h"
// hostap already declares le16 as an integer type.
#define le16 dot11_get_le16
#include "dot11.h"
#undef le16
#include "rx_dma.h"

static const uint8_t ap[] = {2, 10, 11, 12, 13, 14};
static const uint8_t mac[] = {2, 1, 2, 3, 4, 5};
static const uint8_t snap[] = {0xaa, 0xaa, 3, 0, 0, 0, 8, 0};
static const unsigned sizes[] = {1500, 1499, 769};
static unsigned count;
static bool fail_ethernet;

void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    if (fail_ethernet && size == 1514) {
        fail_ethernet = false;
        return NULL;
    }
    return __real_malloc(size);
}

static void check_subframe(sta_ethernet_t packet)
{
    assert(count < 3 && packet.len == sizes[count] + 14);
    assert(!memcmp(packet.bytes, mac, 6) && !memcmp(packet.bytes + 6, ap, 6));
    assert(packet.bytes[12] == 8 && !packet.bytes[13]);
    for (unsigned i = 14; i < packet.len; ++i) {
        assert(packet.bytes[i] == count + 1);
    }
    ++count;
    free(packet.bytes);
}

static station_t *receiver;

static void accept_amsdu(rx_phy_t phy, const uint8_t *frame, size_t len, size_t stripped)
{
    assert(phy.ht && !phy.aggregate && stripped == 8);
    assert(sta_receive_hw(receiver, frame, len, 3, stripped, phy) == STA_DATA);
}

typedef struct {
    const uint8_t *eth[2];
    size_t len[2];
    unsigned n;
} expected_pair_t;

static bool check_pair(void *arg, const dot11_msdu_t *m, bool commit)
{
    expected_pair_t *pair = arg;
    if (commit) {
        unsigned i = pair->n++;
        sta_ethernet_t p = dot11_ethernet(m);
        assert(i < 2 && p.len == pair->len[i] && !memcmp(p.bytes, pair->eth[i], p.len));
        free(p.bytes);
    }
    return true;
}

static void tx_pair(void)
{
    station_t s;
    assert(sta_init(&s, mac, "lab", 6));
    memcpy(s.bssid, ap, 6);
    s.phase = STA_ASSOCIATED;
    s.ht.mcs = 255;
    s.ht.edca[WMM_VIDEO] = (wmm_edca_t){2, 3, 4};
    uint8_t a[800] = {2, 2, 3, 4, 5, 6, [12] = 8, [14] = 0x45, [15] = 5 << 5};
    uint8_t b[800];
    memcpy(a + 6, mac, 6);
    memcpy(b, a, sizeof(b));
    memset(a + 34, 11, sizeof(a) - 34);
    memset(b + 34, 23, sizeof(b) - 34);
    uint8_t frame[STA_MAX_TX];
    personal_t security = {.ptk.alg = WPA_ALG_CCMP};
    for (unsigned protected = 0; protected < 2; ++protected) {
        s.security = protected ? &security : NULL;
        for (unsigned i = 0; i < 4; ++i) {
            size_t alen = 736 + i, offset = (alen + 11) & ~(size_t)3;
            size_t blen = MAX_LLC - offset - 8;
            uint64_t pn = security.ptk.tx_pn;
            assert(!sta_amsdu_pair(&s, a, alen, b, blen + 1, frame));
            assert(security.ptk.tx_pn == pn);
            memset(frame, 0x5a, sizeof(frame));
            size_t n = sta_amsdu_pair(&s, a, alen, b, blen, frame);
            assert(n == QOS_HEADER + MAX_LLC + 16 * protected + STA_FCS);
            assert(frame[0] == 0x88 && frame[1] == (1 | (protected << 6)));
            assert(!memcmp(frame + 4, ap, 6) && !memcmp(frame + 10, mac, 6));
            assert(!memcmp(frame + 16, ap, 6) && frame[24] == 0x85 && frame[25] == 0);
            assert(security.ptk.tx_pn == pn + protected);
            n -= STA_FCS;
            const uint8_t *body = frame + QOS_HEADER;
            if (protected) {
                body = ccmp_decrypt(&security.work, &security.ptk, frame, QOS_HEADER, &n, 0, true);
                assert(body && n == MAX_LLC);
            }
            for (size_t j = alen + 8; j < offset; ++j) {
                assert(!body[j]);
            }
            expected_pair_t pair = {.eth = {a, b}, .len = {alen, blen}};
            assert(dot11_amsdu(mac, body, MAX_LLC, check_pair, &pair) && pair.n == 2);
        }
    }
    puts("PASS  Paired TX A-MSDUs round-trip at the buffer limit with all four paddings and one CCMP PN");
    b[15] = 4 << 5; // different TID in the same category
    assert(!sta_amsdu_pair(&s, a, 50, b, 60, frame));
    a[15] = b[15] = 0;
    s.tx_ba[0].state = BA_ACTIVE;
    assert(!sta_amsdu_pair(&s, a, 50, b, 60, frame));
    s.tx_ba[0].state = BA_STOPPED;
    assert(sta_amsdu_pair(&s, a, 50, b, 60, frame));
#ifdef CONFIG_CEDARMAC_TX_BA_MULTI
    s.tx_ba[5].state = BA_WAIT;
    assert(sta_amsdu_pair(&s, a, 50, b, 60, frame));
    a[15] = b[15] = 5 << 5;
    assert(!sta_amsdu_pair(&s, a, 50, b, 60, frame));
    s.tx_ba[5].state = BA_ACTIVE;
    assert(!sta_amsdu_pair(&s, a, 50, b, 60, frame));
    a[15] = b[15] = 0;
#endif
    b[0] = 4;
    assert(!sta_amsdu_pair(&s, a, 50, b, 60, frame));
    b[0] = a[0] = 1;
    assert(!sta_amsdu_pair(&s, a, 50, b, 60, frame));
    b[0] = a[0] = 2;
    b[12] = 0x88;
    b[13] = 0x8e;
    assert(!sta_amsdu_pair(&s, a, 50, b, 60, frame));
    b[12] = 8;
    b[13] = 0;
    security.ptk.alg = WPA_ALG_TKIP;
    assert(!sta_amsdu_pair(&s, a, 50, b, 60, frame));
    s.security = NULL;
    s.ht.mcs = 0;
    assert(!sta_amsdu_pair(&s, a, 50, b, 60, frame));
    sta_deinit(&s);
    puts("PASS  Station A-MSDU eligibility preserves single-packet and Block ACK paths");
}

static void amsdu(void)
{
    station_t sta;
    assert(sta_init(&sta, mac, "lab", 13));
    memcpy(sta.bssid, ap, 6);
    sta.phase = STA_ASSOCIATED;
    sta.ht.mcs = 255;
    sta.deliver = check_subframe;
    enum { HDR = 26, LEN = CEDARMAC_MAX_AMSDU };
    uint8_t frame[HDR + LEN + 16 + STA_FCS] = {0x88, 2};
    memcpy(frame + 4, mac, 6);
    memcpy(frame + 10, ap, 6);
    memcpy(frame + 16, ap, 6);
    frame[24] = 0x85;
    uint8_t *body = frame + HDR;
    size_t end = 0;
    for (unsigned i = 0; i < 3; ++i) {
        end = (end + 3) & ~(size_t)3;
        uint8_t *sub = body + end;
        memcpy(sub, mac, 6);
        memcpy(sub + 6, ap, 6);
        sub[12] = (sizes[i] + 8) >> 8;
        sub[13] = sizes[i] + 8;
        memcpy(sub + 14, snap, 8);
        memset(sub + 22, i + 1, sizes[i]);
        end += sizes[i] + 22;
    }
    assert(end == LEN);
    // A valid first MSDU can still fail before the netif sees a packet.
    // Account for it once and leave the next allocation usable.
    count = 0;
    fail_ethernet = true;
    assert(sta_receive(&sta, frame, HDR + 1522 + STA_FCS, 1) == STA_IDLE);
    assert(!count && !fail_ethernet && sta.ethernet_nomem == 1);
    for (size_t i = 0; i <= LEN + 1; ++i) {
        count = 0;
        sta_event_t event = sta_receive(&sta, frame, HDR + i + STA_FCS, 1);
        unsigned complete = i == 1522 ? 1 : i == 3045 ? 2 : i == LEN ? 3 : 0;
        assert(count == complete && event == (complete ? STA_DATA : STA_IDLE));
    }
    assert(sta.ethernet_nomem == 1);
    // Corrupt only the last subframe. No earlier packet may escape.
    uint8_t *last = body + 3048;
    const unsigned invalid[] = {1, 6, 12, 14};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        last[invalid[i]] ^= 1;
        assert(sta_receive(&sta, frame, HDR + LEN + STA_FCS, 1) == STA_IDLE && !count);
        last[invalid[i]] ^= 1;
    }
    last[20] = 0x88;
    last[21] = 0x8e;
    assert(sta_receive(&sta, frame, HDR + LEN + STA_FCS, 1) == STA_IDLE && !count);
    last[20] = 8;
    last[21] = 0;
    frame[1] |= 8; // retry
    assert(sta_receive(&sta, frame, HDR + LEN + STA_FCS, 1) == STA_IDLE && !count);
    frame[1] = 2;
    memcpy(body, snap, 6); // ordinary SNAP payload with the A-MSDU bit flipped
    assert(sta_receive(&sta, frame, HDR + LEN + STA_FCS, 1) == STA_IDLE && !count);
    memcpy(body, mac, 6);

    personal_t security = {.ptk.alg = WPA_ALG_CCMP};
    sta.security = &security;
    assert(sta_receive(&sta, frame, HDR + LEN + STA_FCS, 1) == STA_IDLE && !count);
    frame[1] |= 0x40;
    // Construct a protected AP aggregate with PN 1 and TID 5.
    uint8_t nonce[13] = {5, [12] = 1}, aad[24] = {0x88, 0x42, [22] = 5};
    memcpy(nonce + 1, ap, 6);
    memcpy(aad + 2, frame + 4, 18);
    memcpy(security.work.plain, body, LEN);
    memcpy(body, "\1\0\0\x20\0\0\0\0", 8);
    assert(!aes_ccm_ae(security.ptk.material, 16, nonce, 8, security.work.plain, LEN, aad, 24,
                       security.work.crypt, body + 8 + LEN));
    memcpy(body + 8, security.work.crypt, LEN);
    body[34] ^= 4;
    assert(sta_receive(&sta, frame, sizeof(frame), 2) == STA_IDLE && !count);
    body[34] ^= 4;
    assert(sta_receive(&sta, frame, sizeof(frame), 2) == STA_DATA && count == 3);
    assert(sta_receive(&sta, frame, sizeof(frame), 2) == STA_IDLE);
    count = 0;
    body[0] = 2;
    memcpy(body + 8, security.work.plain, LEN);

    // A single maximum-length A-MSDU crosses the last descriptor.
    // Hardware replaces the FCS with status, strips the MIC and pads to words.
    uint8_t raw[RX_PREFIX + ((sizeof(frame) - 8 + 3) & ~(size_t)3)] = {0};
    raw[1] = 0x40;
    raw[3] = 0x10;
    raw[RX_PREFIX] = sizeof(frame) & 255;
    raw[RX_PREFIX + 1] = sizeof(frame) >> 8;
    memcpy(raw + RX_PREFIX + 4, frame, sizeof(frame) - 8 - STA_FCS);
    rx_queue_t q;
    rx_queue_init(&q);
    rx_rearm(&q, RX_POOL - 1);
    size_t left = sizeof(raw) - RX_BUFFER_SIZE;
    assert(left && left <= RX_BUFFER_SIZE);
    memcpy(q.head->buffer, raw, RX_BUFFER_SIZE);
    memcpy(q.head->next->buffer, raw + RX_BUFFER_SIZE, left);
    q.head->next->control = DMA_END | dma_counts(RX_BUFFER_SIZE, left);
    uint8_t *bytes;
    size_t n;
    assert(rx_collect(&q, &bytes, &n) == 2 && n == sizeof(raw));
    receiver = &sta;
    assert(rx_unpack(bytes, n, accept_amsdu) && count == 3);
    receiver = NULL;
    rx_phy_t phy = {.ht = true};
    assert(sta_receive_hw(&sta, frame, sizeof(frame) - 8, 3, 8, phy) == STA_IDLE);
    puts("PASS  A-MSDU padding, bounds, subframe addresses, CCMP integrity and replay");
}

static uint8_t response[37], packets[64];
static bool radio_ready, queue_free;
static unsigned starts, stops;
static unsigned observed;

static void observe(const uint8_t *frame, rx_phy_t phy)
{
    assert(phy.ht && phy.aggregate && phy.mcs == (frame[26] & 7));
    assert(phy.wide == !!(frame[26] & 1) && phy.short_gi == !!(frame[26] & 2));
    ++observed;
}

static bool configure(unsigned slot, const uint8_t *peer, uint8_t tid, uint16_t start)
{
    assert(slot == 0 && tid == 5);
    if (!peer) {
        ++stops;
        return true;
    }
    assert(!memcmp(ap, peer, 6) && start == 4094);
    ++starts;
    return radio_ready;
}

static bool submit(const uint8_t *frame, size_t len)
{
    assert(len <= sizeof(response) && frame[0] == 0xd0 && frame[24] == 3);
    assert(!memcmp(frame + 4, ap, 6) && !memcmp(frame + 10, mac, 6));
    memcpy(response, frame, len);
    return queue_free;
}

static void receive(sta_ethernet_t packet)
{
    assert(packet.len == 15 && count < sizeof(packets));
    packets[count++] = packet.bytes[14];
    free(packet.bytes);
}

// Simulate hardware-verified CCMP with eight bytes of MIC stripped.
static sta_event_t priority_data(station_t *sta, int64_t now, unsigned seq, uint8_t pn, uint8_t tid)
{
    uint8_t frame[26 + 8 + 9 + STA_FCS] = {0x88, 0x42};
    memcpy(frame + 4, mac, 6);
    memcpy(frame + 10, ap, 6);
    memcpy(frame + 16, ap, 6);
    frame[22] = seq << 4;
    frame[23] = seq >> 4;
    frame[24] = tid;
    frame[26] = pn;
    frame[29] = 0x20;
    memcpy(frame + 34, snap, 8);
    frame[42] = pn;
    rx_phy_t phy = {.ht = true, .aggregate = true, .mcs = pn & 7, .wide = pn & 1, .short_gi = pn & 2};
    return sta_receive_hw(sta, frame, sizeof(frame), now, 8, phy);
}

static sta_event_t data(station_t *sta, int64_t now, unsigned seq, uint8_t pn)
{
    return priority_data(sta, now, seq, pn, 5);
}

static void block_ack(void)
{
    station_t sta;
    count = 0;
    assert(sta_init(&sta, mac, "lab", 13));
    memcpy(sta.bssid, ap, 6);
    sta.phase = STA_ASSOCIATED;
    sta.deadline_ms = 10000;
    sta.ht.mcs = 255;
    sta.submit = submit;
    sta.deliver = receive;
    sta.observe = observe;
    sta.configure_ba = configure;
    personal_t security = {.ptk.alg = WPA_ALG_CCMP};
    sta.security = &security;

    uint8_t action[37] = {0xd0};
    memcpy(action + 4, mac, 6);
    memcpy(action + 10, ap, 6);
    memcpy(action + 16, ap, 6);
    // TID 5, immediate BA, buffer 8, timeout 500 TU, SSN 4094
    memcpy(action + 24, "\3\0\x55\x17\x02\xf4\1\xe0\xff", 9);
    action[10] ^= 1;
    sta_receive(&sta, action, sizeof(action), 0);
    assert(!response[0]);
    action[10] ^= 1;
    action[27] &= ~2;
    sta_receive(&sta, action, sizeof(action), 0);
    assert(!starts && response[27] == 37);
    action[27] |= 2;
    sta_receive(&sta, action, sizeof(action), 0);
    assert(starts == 1 && !stops && response[27] == 37);
    radio_ready = true;
    sta_receive(&sta, action, sizeof(action), 0);
    assert(starts == 2 && stops == 1 && !sta.ba[0].window.size); // submit failed
    queue_free = true;
    sta_receive(&sta, action, sizeof(action), 1);
    assert(starts == 3 && stops == 1);
    assert(!memcmp(response + 24, "\3\1\x55\0\0\x16\2\xf4\1", 9));
    assert(sta.ba[0].window.size == 8 && sta.ba[0].window.head == 4094);

    assert(data(&sta, 2, 0, 3) == STA_IDLE);
    assert(data(&sta, 3, 0, 3) == STA_IDLE);
    assert(sta.ba[0].window.queued == 1 && !security.ptk.rx_pn[5]);
    assert(data(&sta, 4, 4094, 1) == STA_DATA);
    sta_receive(&sta, action, sizeof(action), 5); // repeated request
    assert(starts == 3 && sta.ba[0].window.head == 4095 && sta.ba[0].window.queued == 1);
    assert(data(&sta, 6, 4095, 2) == STA_DATA);
    assert(count == 3 && !memcmp(packets, "\1\2\3", 3) && security.ptk.rx_pn[5] == 3);
    assert(observed == 3);
    assert(data(&sta, 7, 4095, 4) == STA_IDLE); // old sequence
    assert(data(&sta, 8, 1000, 3) == STA_IDLE); // stale PN cannot move the window
    assert(sta.ba[0].window.head == 1 && sta.ba[0].window.duplicate == 2);
    uint8_t corrupt[64] = {0x88, 0x42, [23] = 42, [24] = 5, [26] = 48, [29] = 0x20};
    memcpy(corrupt + 4, mac, 6);
    memcpy(corrupt + 10, ap, 6);
    assert(sta_receive(&sta, corrupt, sizeof(corrupt), 9) == STA_IDLE);
    assert(sta.ba[0].window.head == 1 && security.ptk.rx_pn[5] == 3);
    assert(data(&sta, 10, 3, 6) == STA_IDLE);
    assert(data(&sta, 20, 2, 5) == STA_IDLE);
    int64_t now = 10 + RX_GAP_MS;
    sta_tick(&sta, now - 1);
    assert(count == 3);
    sta_tick(&sta, now);
    assert(count == 5 && packets[3] == 5 && packets[4] == 6 && sta.ba[0].window.skipped == 1);
    assert(observed == 5);
    assert(data(&sta, ++now, 6, 9) == STA_IDLE);
    uint8_t bar[24] = {0x84, [16] = 4, [17] = 0x40, [18] = 0x60};
    memcpy(bar + 4, mac, 6);
    memcpy(bar + 10, ap, 6);
    sta_receive(&sta, bar, sizeof(bar), ++now);
    assert(count == 5); // different TID
    bar[17] = 0x50;
    sta_receive(&sta, bar, sizeof(bar), ++now);
    assert(count == 6 && packets[5] == 9 && sta.ba[0].window.head == 7);
    assert(data(&sta, ++now, 10, 13) == STA_IDLE);
    ++sta.tx_epoch; // do not deliver old DMA copies across a key change
    assert(data(&sta, ++now, 22, 25) == STA_IDLE);
    assert(count == 6 && sta.ba[0].window.head == 15 && sta.ba[0].window.queued == 1);
    assert(sta.ba[0].window.skipped == 10 && security.ptk.rx_pn[5] == 9);
    sta_tick(&sta, now + 511);
    assert(count == 7 && packets[6] == 25 && sta.ba[0].window.size);
    now += 512;
    sta_tick(&sta, now);
    assert(!sta.ba[0].window.size && response[25] == 2 && response[28] == 39 && stops == 2);
    action[27] = 0xd6;
    action[28] = 0;
    sta_receive(&sta, action, sizeof(action), ++now);
    assert(sta.ba[0].window.size == 3);
    action[25] = 2;
    action[27] = 0x50;
    sta_receive(&sta, action, 34, ++now);
    assert(sta.ba[0].window.size); // recipient DELBA
    action[27] |= 8;
    sta_receive(&sta, action, 34, ++now);
    assert(!sta.ba[0].window.size && stops == 3);
    action[25] = 0;
    action[27] = 0x16;
    sta_receive(&sta, action, sizeof(action), ++now);
    assert(data(&sta, ++now, 0, 30) == STA_IDLE && sta.ba[0].window.queued == 1);

    // A retry on a busy channel may arrive well after 30 ms. Do not
    // advance the replay counter past it, even across the sequence wrap.
    now += 50;
    sta_tick(&sta, now);
    assert(count == 7 && sta.ba[0].window.queued == 1 && security.ptk.rx_pn[5] == 25);
    assert(data(&sta, ++now, 4094, 28) == STA_DATA);
    assert(data(&sta, ++now, 4095, 29) == STA_DATA);
    assert(count == 10 && packets[7] == 28 && packets[8] == 29 && packets[9] == 30);
    assert(!sta.ba[0].window.skipped && !sta.ba[0].window.queued && security.ptk.rx_pn[5] == 30);
    assert(data(&sta, ++now, 1, 29) == STA_IDLE && count == 10);

    // A new request replaces the agreement. Its 16 TU inactivity
    // timeout expires before the normal gap timer.
    assert(data(&sta, ++now, 2, 32) == STA_IDLE && sta.ba[0].window.queued == 1);
    ++action[26];
    action[29] = 16;
    action[30] = 0;
    sta_receive(&sta, action, sizeof(action), ++now);
    assert(count == 11 && packets[10] == 32 && stops == 4);
    assert(data(&sta, ++now, 0, 35) == STA_IDLE && sta.ba[0].window.queued == 1);
    sta_tick(&sta, now + 16);
    assert(count == 11 && sta.ba[0].window.size);
    now += 17;
    sta_tick(&sta, now);
    assert(count == 12 && packets[11] == 35 && !sta.ba[0].window.size && stops == 5);

    // A driver shutdown must still discard buffered packets.
    sta_receive(&sta, action, sizeof(action), ++now);
    assert(data(&sta, ++now, 0, 38) == STA_IDLE && sta.ba[0].window.queued == 1);
    sta.security = NULL;
    sta_deinit(&sta);
    assert(stops == 6 && count == 12);
    puts("PASS  Delayed retries, agreement replacement, short inactivity timeout and shutdown");
    puts("PASS  Block ACK negotiation, sequence wrap, gap timeout, BAR, replay and teardown");
}

static void receive_limit(void)
{
    station_t sta;
    count = observed = 0;
    radio_ready = queue_free = true;
    assert(sta_init(&sta, mac, "lab", 6));
    memcpy(sta.bssid, ap, 6);
    sta.phase = STA_ASSOCIATED;
    sta.deadline_ms = 10000;
    sta.ht.mcs = 255;
    sta.submit = submit;
    sta.deliver = receive;
    sta.configure_ba = configure;
    personal_t security = {.ptk.alg = WPA_ALG_CCMP};
    sta.security = &security;

    // Request 64 slots. The response must cap this independently of TX.
    uint8_t action[37] = {0xd0};
    memcpy(action + 4, mac, 6);
    memcpy(action + 10, ap, 6);
    memcpy(action + 16, ap, 6);
    memcpy(action + 24, "\3\0\x55\x17\x10\0\0\xe0\xff", 9);
    sta_receive(&sta, action, sizeof(action), 0);
    rx_window_t *w = &sta.ba[0].window;
    unsigned params = response[29] | (response[30] << 8);
    assert(!response[27] && !response[28] && params == (0x16 | (RX_WINDOW << 6)));
    assert(w->size == RX_WINDOW && w->head == 4094);
    // Fill every out-of-order slot across sequence wrap, then close the
    // very first gap. All payloads must survive the source buffer's reuse.
    for (unsigned i = RX_WINDOW - 1; i; --i) {
        assert(data(&sta, RX_WINDOW - i, (4094 + i) & 4095, i + 1) == STA_IDLE);
    }
    assert(!count && w->queued == RX_WINDOW - 1 && !w->skipped && !w->no_memory);
    assert(data(&sta, RX_WINDOW, 4094, 1) == STA_DATA);
    assert(count == RX_WINDOW && w->head == RX_WINDOW - 2 && !w->queued);
    for (unsigned i = 0; i < count; ++i) {
        assert(packets[i] == i + 1);
    }

    // The next member beyond the far edge forces one skip. The other
    // holes expire only after the full gap timer has elapsed.
    assert(data(&sta, 50, w->head + RX_WINDOW, RX_WINDOW + 1) == STA_IDLE);
    assert(w->skipped == 1 && w->queued == 1);
    assert(!w->skipped_timeout && !w->skipped_bar);
    sta_tick(&sta, 50 + RX_GAP_MS - 1);
    assert(count == RX_WINDOW);
    sta_tick(&sta, 50 + RX_GAP_MS);
    assert(w->skipped == RX_WINDOW && !w->queued && count == RX_WINDOW + 1);
    assert(w->skipped_timeout == RX_WINDOW - 1 && !w->skipped_bar);
    assert(packets[RX_WINDOW] == RX_WINDOW + 1);
    assert(data(&sta, 160, w->head + RX_WINDOW - 1, RX_WINDOW + 2) == STA_IDLE);
    rx_window_bar(w, w->head + RX_WINDOW - 1, 161);
    assert(w->skipped == 2 * RX_WINDOW - 1);
    assert(w->skipped_bar == RX_WINDOW - 1 && w->skipped_timeout == RX_WINDOW - 1);
    assert(!w->queued && count == RX_WINDOW + 2 && packets[RX_WINDOW + 1] == RX_WINDOW + 2);
    assert(data(&sta, 162, w->head + RX_WINDOW - 1, RX_WINDOW + 3) == STA_IDLE);
    assert(w->queued == 1);
    sta.security = NULL;
    sta_deinit(&sta);
    assert(!w->queued && count == RX_WINDOW + 2);
    printf("PASS  %u-frame RX agreement, full reorder, wrap, gap, BAR and cleanup\n", RX_WINDOW);
}

#ifdef CONFIG_CEDARMAC_RX_BA_MULTI
static uint8_t slots[2];

static bool configure_pair(unsigned slot, const uint8_t *peer, uint8_t tid, uint16_t start)
{
    assert(slot < 2);
    if (peer) {
        assert(!slots[slot] && !memcmp(peer, ap, 6) && start == 4094);
        slots[slot] = tid + 1;
    } else {
        assert(slots[slot] == tid + 1);
        slots[slot] = 0;
    }
    return true;
}

static void receive_priorities(void)
{
    station_t s;
    count = 0;
    queue_free = true;
    assert(sta_init(&s, mac, "lab", 6));
    memcpy(s.bssid, ap, 6);
    s.phase = STA_ASSOCIATED;
    s.deadline_ms = 10000;
    s.ht.mcs = 255;
    s.submit = submit;
    s.deliver = receive;
    s.configure_ba = configure_pair;
    personal_t security = {.ptk.alg = WPA_ALG_CCMP};
    s.security = &security;

    uint8_t action[37] = {0xd0, [24] = 3, [26] = 1, [27] = 2, [28] = 2,
                          [29] = 20, [31] = 0xe0, [32] = 0xff};
    memcpy(action + 4, mac, 6);
    memcpy(action + 10, ap, 6);
    memcpy(action + 16, ap, 6);
    sta_receive(&s, action, sizeof(action), 1);
    assert(!response[27] && slots[0] == 1 && !slots[1]);
    action[27] = (5 << 2) | 2;
    action[29] = 0;
    sta_receive(&s, action, sizeof(action), 2);
    assert(!response[27] && slots[0] == 1 && slots[1] == 6);
    action[27] = (1 << 2) | 2;
    sta_receive(&s, action, sizeof(action), 3);
    assert(response[27] == 37 && slots[0] == 1 && slots[1] == 6);

    // The same SSN in different priority queues belongs to different
    // reorder windows. Only the first TID times out.
    assert(priority_data(&s, 4, 4095, 2, 0) == STA_IDLE);
    assert(priority_data(&s, 5, 4095, 5, 5) == STA_IDLE && sta_rx_pending(&s));
    assert(priority_data(&s, 6, 4094, 1, 0) == STA_DATA);
    assert(count == 2 && packets[0] == 1 && packets[1] == 2 && sta_rx_pending(&s));
    assert(security.ptk.rx_pn[0] == 2 && security.ptk.rx_pn[5] == 0);
    sta_tick(&s, 27);
    assert(!slots[0] && slots[1] == 6 && s.ba[1].window.queued == 1);

    // A duplicate request must find slot 1 even after slot 0 was freed.
    action[27] = (5 << 2) | 2;
    sta_receive(&s, action, sizeof(action), 28);
    assert(!slots[0] && !response[27] && s.ba[1].window.queued == 1);
    action[27] = (1 << 2) | 2;
    queue_free = false;
    sta_receive(&s, action, sizeof(action), 29);
    assert(!slots[0] && slots[1] == 6 && s.ba[1].window.queued == 1);
    queue_free = true;
    sta_receive(&s, action, sizeof(action), 30);
    assert(slots[0] == 2 && slots[1] == 6);
    assert(priority_data(&s, 31, 0, 9, 1) == STA_IDLE);
    uint8_t bar[24] = {0x84, [16] = 4, [17] = 0x50, [18] = 0xf0, [19] = 0xff};
    memcpy(bar + 4, mac, 6);
    memcpy(bar + 10, ap, 6);
    sta_receive(&s, bar, sizeof(bar), 32);
    assert(count == 3 && packets[2] == 5 && s.ba[0].window.queued == 1);
    assert(!s.ba[1].window.queued && security.ptk.rx_pn[5] == 5);
    action[25] = 2;
    action[27] = 0x18;
    sta_receive(&s, action, 34, 33);
    assert(count == 4 && packets[3] == 9 && !sta_rx_pending(&s));
    assert(!slots[0] && slots[1] == 6);
    assert(priority_data(&s, 34, 1, 7, 5) == STA_IDLE && sta_rx_pending(&s));
    s.security = NULL;
    sta_deinit(&s);
    assert(!slots[0] && !slots[1] && !sta_rx_pending(&s) && count == 4);
    puts("PASS  Two RX agreements keep separate reorder queues through timeout, reuse, BAR and DELBA");
}
#endif

static void transmit_block_ack(void)
{
    station_t sta;
    assert(sta_init(&sta, mac, "lab", 13));
    memcpy(sta.bssid, ap, 6);
    sta.submit = submit;
    assert(!sta_start_tx_ba(&sta, 0, 0, 1));
    sta.phase = STA_ASSOCIATED;
    sta.deadline_ms = 10000;
    assert(!sta_start_tx_ba(&sta, 0, 0, 1));
    sta.ht.mcs = 255;
    queue_free = false;
    assert(!sta_start_tx_ba(&sta, 0, 4095, 1) && sta.tx_ba[0].state == BA_IDLE);
    queue_free = true;
    assert(sta_start_tx_ba(&sta, 0, 4095, 1) && sta.tx_ba[0].state == BA_WAIT);
    assert(!memcmp(response + 24, "\3\0\1\2\2\0\0\xf0\xff", 9));
    assert(!sta_start_tx_ba(&sta, 0, 4095, 2));
    uint8_t action[37] = {0xd0};
    memcpy(action + 4, mac, 6);
    memcpy(action + 10, ap, 6);
    memcpy(action + 16, ap, 6);
    memcpy(action + 24, "\3\1\1\0\0\2\x10\x64\0", 9);
    for (size_t len = 0; len < sizeof(action); ++len) {
        sta_receive(&sta, action, len, 2);
        assert(sta.tx_ba[0].state == BA_WAIT);
    }
    const unsigned mismatch[] = {4, 10, 16, 24, 26, 29};
    for (unsigned i = 0; i < sizeof(mismatch) / sizeof(*mismatch); ++i) {
        action[mismatch[i]] ^= 4;
        sta_receive(&sta, action, sizeof(action), 3);
        action[mismatch[i]] ^= 4;
        assert(sta.tx_ba[0].state == BA_WAIT);
    }
    station_t pending = sta;
    sta_receive(&sta, action, sizeof(action), 4);
    assert(sta.tx_ba[0].state == BA_ACTIVE && sta.tx_ba[0].window == 8 && sta.tx_ba[0].timeout_tu == 100);
    assert(!sta_start_tx_ba(&sta, 0, 0, 5));
    station_t expire = sta;
    sta_tick(&expire, 106);
    assert(expire.tx_ba[0].state == BA_ACTIVE);
    sta_tick(&expire, 107);
    assert(expire.tx_ba[0].state == BA_STOPPED && !expire.tx_ba[0].window);
    assert(!memcmp(response + 24, "\3\2\0\x08\x27\0", 6));
    action[27] = 37;
    sta_receive(&sta, action, sizeof(action), 5); // stale rejection
    assert(sta.tx_ba[0].state == BA_ACTIVE);
    station_t denied = pending;
    sta_receive(&denied, action, sizeof(action), 5);
    assert(denied.tx_ba[0].state == BA_STOPPED && !sta_start_tx_ba(&denied, 0, 0, 6));
    action[27] = 0;
    action[30] = 0;
    for (unsigned param = 0; param < 256; ++param) {
        station_t test = pending;
        action[29] = param & 0xc3;
        sta_receive(&test, action, sizeof(action), 7);
        bool valid = (param & 2) && param >= 128;
        assert(test.tx_ba[0].state == (valid ? BA_ACTIVE : BA_STOPPED));
        assert(test.tx_ba[0].window == (valid ? param >> 6 : 0));
    }
    sta_tick(&pending, 201);
    assert(pending.tx_ba[0].state == BA_BACKOFF);
    sta_receive(&pending, action, sizeof(action), 202);
    assert(pending.tx_ba[0].state == BA_BACKOFF && !sta_start_tx_ba(&pending, 0, 1, 500));
    sta_tick(&pending, 1201);
    assert(sta_start_tx_ba(&pending, 0, 1, 1201));
    assert(response[26] == 2 && response[31] == 0x10 && !response[32]);
    sta_receive(&pending, action, sizeof(action), 1202); // stale dialog token
    assert(pending.tx_ba[0].state == BA_WAIT);
    sta_tick(&pending, 1401);
    sta_tick(&pending, 2401);
    assert(sta_start_tx_ba(&pending, 0, 2, 2401));
    sta_tick(&pending, 2601);
    sta_tick(&pending, 3601);
    assert(pending.tx_ba[0].state == BA_STOPPED && !sta_start_tx_ba(&pending, 0, 3, 3601));
    action[25] = 2;
    action[27] = 8;
    sta_receive(&sta, action, 34, 8); // AP is the originator
    assert(sta.tx_ba[0].state == BA_ACTIVE);
    action[27] = 16;
    sta_receive(&sta, action, 34, 9); // different TID
    assert(sta.tx_ba[0].state == BA_ACTIVE);
    action[27] = 0;
    sta_receive(&sta, action, 34, 10);
    assert(sta.tx_ba[0].state == BA_STOPPED && !sta.tx_ba[0].window);
    assert(sta_tick(&sta, sta.deadline_ms) == STA_DISCONNECTED);
    assert(sta.tx_ba[0].state == BA_IDLE && sta.tx_ba[0].token == 1);
    puts("PASS  TX Block ACK start, peer, token, policy, window, timeout, directional DELBA and reset");
}

static void transmit_priorities(void)
{
    station_t s;
    assert(sta_init(&s, mac, "lab", 13));
    memcpy(s.bssid, ap, 6);
    s.submit = submit;
    s.phase = STA_ASSOCIATED;
    s.deadline_ms = 10000;
    s.ht.mcs = 255;
    queue_free = true;
    uint8_t action[37] = {0xd0};
    memcpy(action + 4, mac, 6);
    memcpy(action + 10, ap, 6);
    memcpy(action + 16, ap, 6);
    action[24] = 3;
    action[25] = 1;
    assert(!sta_start_tx_ba(&s, STA_TX_TIDS, 0, 1));
    assert(!sta_start_tx_ba(&s, 0, 4096, 1));
    for (unsigned tid = 0; tid < STA_TX_TIDS; ++tid) {
        unsigned seq = 4095 - tid;
        unsigned window = 2 + tid % 7;
        assert(sta_start_tx_ba(&s, tid, seq, 1));
        assert(response[27] == (2 | (tid << 2)) && response[28] == 2);
        assert(response[31] == (uint8_t)(seq << 4) && response[32] == seq >> 4);
        assert(sta_tx_ba_waiting(&s) && !sta_start_tx_ba(&s, (tid + 1) % STA_TX_TIDS, 0, 1));
        action[26] = response[26];
        action[29] = (window << 6) | (tid << 2) | 2;
        action[30] = window >> 2;
        action[31] = tid == 1 ? 20 : 0;
        action[29] ^= 32; // Same dialog token on an unsupported TID.
        sta_receive(&s, action, sizeof(action), 2);
        assert(sta_tx_ba_waiting(&s));
        action[29] ^= 32;
        sta_receive(&s, action, sizeof(action), 3);
        assert(!sta_tx_ba_waiting(&s) && s.tx_ba[tid].window == window);
        assert(sta_tx_ba_active(&s) == (1u << (tid + 1)) - 1);
    }
#ifdef CONFIG_CEDARMAC_TX_BA_MULTI
    assert(sta_tx_ba_active(&s) == 255);
    sta_tick(&s, 24);
    assert(sta_tx_ba_active(&s) == 253 && response[27] == 0x18 && response[28] == 39);
    action[25] = 2;
    action[27] = 0x68;
    sta_receive(&s, action, 34, 25); // The originator can only close RX.
    assert(sta_tx_ba_active(&s) == 253);
    action[27] = 0x60;
    sta_receive(&s, action, 34, 26);
    assert(sta_tx_ba_active(&s) == 189 && s.tx_ba[7].state == BA_ACTIVE);
    sta_stop_tx_ba(&s, 7);
    assert(sta_tx_ba_active(&s) == 61 && response[27] == 0x78 && response[28] == 37);
    assert(sta_tick(&s, s.deadline_ms) == STA_DISCONNECTED && !sta_tx_ba_active(&s));
    for (unsigned tid = 0; tid < STA_TX_TIDS; ++tid) {
        assert(s.tx_ba[tid].state == BA_IDLE && s.tx_ba[tid].token == 1);
    }
    puts("PASS  Eight concurrent TX Block ACK agreements, individual deadlines, teardown and link reset");
#endif
    sta_deinit(&s);
}

int main(void)
{
    amsdu();
    tx_pair();
    block_ack();
    receive_limit();
#ifdef CONFIG_CEDARMAC_RX_BA_MULTI
    receive_priorities();
#endif
    transmit_block_ack();
    transmit_priorities();
}
