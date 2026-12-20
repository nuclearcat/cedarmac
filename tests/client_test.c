// SPDX-License-Identifier: MIT
// Client-only tests. All simulated AP traffic stays in memory.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "station.h"
#include "ht_ies.h"
#include "lwip/acd.h"
#include "lwip/dhcp.h"
#include "lwip/etharp.h"
#include "lwip/inet_chksum.h"
#include "lwip/init.h"
#include "lwip/prot/dhcp.h"
#include "lwip/prot/icmp.h"
#include "lwip/raw.h"
#include "netif/ethernet.h"

static const uint8_t mac[] = {2, 1, 2, 3, 4, 5};
static const uint8_t ap[] = {2, 6, 7, 8, 9, 10};
static const uint8_t router[] = {2, 10, 11, 12, 13, 14};
static const uint8_t all[] = {255, 255, 255, 255, 255, 255};

static station_t sta;
static uint8_t tx[STA_MAX_TX];
static size_t tx_len;
static sta_ethernet_t eth;
static void capture(sta_ethernet_t packet)
{
    eth = packet;
}
static int64_t now = 0;

unsigned lwip_port_rand(void) { return 23; }

static void header(uint8_t *f, uint8_t type, const uint8_t *dest)
{
    f[0] = type;
    memcpy(f + 4, dest, 6);
    memcpy(f + 10, ap, 6);
    memcpy(f + 16, ap, 6);
}

static void scan_fallback(void)
{
    station_t s;
    for (unsigned channel = 1; channel <= STA_MAX_CHANNEL; ++channel) {
        assert(sta_init(&s, mac, "lab", channel));
        for (unsigned i = 0; i < 15; ++i) {
            assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == channel);
        }
        assert(sta_init(&s, mac, "lab", channel));
        s.scan_fallback = true;
        unsigned cycle = STA_SCAN_CHANNELS + (channel > STA_SCAN_CHANNELS);
        for (unsigned pass = 0; pass < 2; ++pass) {
            unsigned seen = 0;
            for (unsigned i = 0; i < cycle; ++i) {
                assert(sta_tick(&s, s.deadline_ms) == STA_TUNE);
                assert(i || s.channel == channel);
                assert(s.channel && (s.channel <= STA_SCAN_CHANNELS || s.channel == channel));
                assert(!(seen & (1u << s.channel)));
                seen |= 1u << s.channel;
            }
        }
    }

    // The AP moved from 13 to 11. Its beacon leaks onto other channels
    // and has HT Operation but no DS parameter set.
    assert(sta_init(&s, mac, "lab", 13));
    s.scan_fallback = s.ht_enabled = s.allow_ht40 = true;
    sta_set_scan_sleep(&s, true);
    uint8_t beacon[41 + sizeof(ht_ies) + STA_FCS] = {0};
    header(beacon, 0x80, all);
    beacon[34] = 1;
    memcpy(beacon + 36, "\0\3lab", 5);
    memcpy(beacon + 41, ht_ies, sizeof(ht_ies));
    beacon[41 + 30] = 11;
    for (unsigned i = 0; i < 12; ++i) {
        assert(sta_tick(&s, s.deadline_ms) == STA_TUNE);
        if (s.channel == 9) {
            // A fallback channel may not use an unscanned upper half.
            station_t other = s;
            beacon[41 + 30] = 9;
            beacon[41 + 31] = 5;
            assert(sta_receive(&other, beacon, sizeof(beacon), s.deadline_ms) == STA_FOUND);
            assert(other.ht.mcs && !other.ht.secondary);
            beacon[41 + 30] = 11;
            beacon[41 + 31] = 7;
        }
        if (s.channel == 11) {
            break;
        }
        assert(sta_receive(&s, beacon, sizeof(beacon), s.deadline_ms) == STA_IDLE);
    }
    assert(s.channel == 11);
    assert(sta_receive(&s, beacon, sizeof(beacon), s.deadline_ms) == STA_FOUND);
    assert(s.ht.secondary == 3);
    s.phase = STA_ASSOCIATED;
    assert(sta_tick(&s, s.deadline_ms) == STA_DISCONNECTED);
    assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == 11);
    // Reconnect now starts on 11. Passing the configured channel (13)
    // must not end the pass before the remaining channels are checked.
    station_t missing = s;
    for (unsigned i = 0; i < 11; ++i) {
        assert(sta_tick(&missing, missing.deadline_ms) == STA_TUNE);
        assert(missing.channel == (i ? i : 13));
    }
    assert(sta_tick(&missing, missing.deadline_ms) == STA_IDLE && missing.phase == STA_SCAN_WAIT);
    assert(sta_tick(&missing, missing.deadline_ms) == STA_TUNE && missing.channel == 11);
    assert(sta_receive(&s, beacon, sizeof(beacon), s.deadline_ms) == STA_FOUND);
    assert(s.ht.mcs && !s.ht.secondary); // HT20 cooldown
    puts("PASS  Fixed and preferred channels, AP channel change and HT40 fallback bounds");
}

static void join(void)
{
    assert(!sta_init(&sta, mac, "", 0));
    assert(!sta_init(&sta, mac, "beyond thirty-two bytes of SSID length", 0));
    assert(sta_init(&sta, mac, "0123456789abcdef0123456789abcdef", STA_MAX_CHANNEL));
    assert(sta.ssid_len == STA_MAX_SSID);
    assert(!sta_init(&sta, mac, "lab", 14));
    assert(sta_init(&sta, mac, "lab", 0));
    for (unsigned i = 0; i <= STA_SCAN_CHANNELS; ++i) {
        assert(sta_tick(&sta, now) == STA_TUNE);
        assert(sta.channel == 1 + i % STA_SCAN_CHANNELS);
        now = sta.deadline_ms;
    }

    assert(sta_init(&sta, mac, "lab", 6));
    assert(sta_tick(&sta, now) == STA_TUNE && sta.channel == 6);
    uint8_t beacon[64] = {0};
    const uint8_t tags[] = {0, 3, 'l', 'a', 'b', 1, 2, 0x8c, 24, 3, 1, 6};
    const size_t n = 36 + sizeof(tags) + STA_FCS;
    header(beacon, 0x80, all);
    beacon[32] = 100;
    beacon[34] = 1;
    memcpy(beacon + 36, tags, sizeof(tags));

    for (size_t i = 0; i < n; ++i) {
        // Ignore truncated headers and tags. A complete SSID by itself is valid.
        station_t copy = sta;
        sta_receive(&copy, beacon, i, now);
        if (i < 36 + 5 + STA_FCS) {
            assert(copy.phase == STA_SCANNING);
        }
    }
    beacon[38] = 'x';
    assert(sta_receive(&sta, beacon, n, now) == STA_IDLE);
    beacon[38] = 'l';
    beacon[47] = 1;
    assert(sta_receive(&sta, beacon, n, now) == STA_IDLE);
    beacon[47] = 6;
    beacon[34] |= 0x10;
    assert(sta_receive(&sta, beacon, n, now) == STA_PROTECTED);
    beacon[34] = 1;
    beacon[48] = 48; // RSN
    assert(sta_receive(&sta, beacon, n + 2, now) == STA_PROTECTED);
    memcpy(beacon + 48, "\xdd\x04\x00\x50\xf2\x01", 6);
    assert(sta_receive(&sta, beacon, n + 6, now) == STA_PROTECTED);
    assert(sta_receive(&sta, beacon, n, now) == STA_FOUND);
    assert(sta.phase == STA_AUTHENTICATING && sta.rate == 11);
    assert(sta.beacon_interval_tu == 100);
    assert(sta.supported_rates == ((1u << 11) | (1u << 10)));
    station_t extended;
    assert(sta_init(&extended, mac, "lab", 6));
    assert(sta_tick(&extended, now) == STA_TUNE);
    memcpy(beacon + n - STA_FCS, "\x32\x03\x30\x6c\xff", 5);
    assert(sta_receive(&extended, beacon, n + 5, now) == STA_FOUND);
    assert(extended.rate == 11 && extended.supported_rates ==
           (sta.supported_rates | (1u << 9) | (1u << 12)));
    for (int i = 0; i < 4; ++i) {
        assert(sta_tick(&sta, now) == STA_SEND_REQUEST);
        assert(sta_tick(&sta, now) == STA_IDLE);
        now = sta.deadline_ms;
    }
    assert(sta_tick(&sta, now) == STA_NO_RESPONSE);
    assert(sta_tick(&sta, now) == STA_TUNE && sta.channel == 6);

    uint8_t auth[34] = {0};
    header(auth, 0xb0, mac);
    auth[26] = 2;
    auth[28] = 13;
    assert(sta_receive(&sta, beacon, n, now) == STA_FOUND);
    assert(sta_tick(&sta, now) == STA_SEND_REQUEST);
    assert(sta_receive(&sta, auth, sizeof(auth), now) == STA_REJECTED);
    assert(sta.reason == 13 && sta.phase == STA_SCANNING);
    assert(sta_tick(&sta, now) == STA_TUNE);
    assert(sta_receive(&sta, beacon, n, now) == STA_IDLE);
    now = sta.retry_after_ms;
    assert(sta_receive(&sta, beacon, n, now) == STA_FOUND);
    assert(sta_tick(&sta, now) == STA_SEND_REQUEST);
    assert(sta_request(&sta, tx) == 34 && tx[0] == 0xb0 && tx[26] == 1);
    assert(!memcmp(tx + 4, ap, 6) && !memcmp(tx + 10, mac, 6) && !memcmp(tx + 16, ap, 6));
    auth[28] = 0;
    auth[10] ^= 4;
    assert(sta_receive(&sta, auth, sizeof(auth), now) == STA_IDLE);
    assert(sta.phase == STA_AUTHENTICATING);
    auth[10] ^= 4;
    sta_receive(&sta, auth, sizeof(auth), now);
    assert(sta.phase == STA_ASSOCIATING && sta_tick(&sta, now) == STA_SEND_REQUEST);
    assert(sta_request(&sta, tx) == 53 && tx[0] == 0 && tx[29] == 3);
    assert(tx[26] == 10 && tx[27] == 0);
    assert(!memcmp(tx + 30, "lab", 3));
    uint8_t assoc[34] = {0};
    header(assoc, 0x10, mac);
    assoc[28] = 1;
    assoc[29] = 0xc0;
    assert(sta_receive(&sta, assoc, sizeof(assoc) - 1, now) == STA_IDLE);
    assoc[4] ^= 4;
    assert(sta_receive(&sta, assoc, sizeof(assoc), now) == STA_IDLE);
    assoc[4] ^= 4;
    assoc[16] ^= 4;
    assert(sta_receive(&sta, assoc, sizeof(assoc), now) == STA_IDLE);
    assoc[16] ^= 4;
    station_t rejected = sta;
    assoc[26] = 17;
    assert(sta_receive(&rejected, assoc, sizeof(assoc), now) == STA_REJECTED);
    assert(rejected.phase == STA_SCANNING && rejected.reason == 17);
    assoc[26] = 0;
    station_t invalid_aid = sta;
    assoc[29] = 0xc8;
    assert(sta_receive(&invalid_aid, assoc, sizeof(assoc), now) == STA_CONNECTED && !invalid_aid.aid);
    assoc[29] = 0xc0;
    assert(sta_receive(&sta, assoc, sizeof(assoc), now) == STA_CONNECTED);
    assert(sta.phase == STA_ASSOCIATED && sta.aid == 1);
    int64_t timeout = sta.deadline_ms;
    assert(sta_receive(&sta, beacon, n, now + 100) == STA_IDLE);
    assert(sta.deadline_ms == timeout + 100);
    station_t copy = sta;
    beacon[34] |= 0x10;
    assert(sta_receive(&copy, beacon, n, now + 200) == STA_DISCONNECTED && !copy.aid);
    puts("PASS  Scan, security filtering, retries, rejection and association");
}

static sta_tim_t observed_tim;
static unsigned tim_callbacks;

static void capture_beacon(sta_tim_t tim)
{
    observed_tim = tim;
    ++tim_callbacks;
}

static void power_frames(void)
{
    station_t s = sta;
    assert(s.phase == STA_ASSOCIATED);
    s.on_beacon = capture_beacon;
    uint8_t frame[320] = {0};
    header(frame, 0x80, all);
    frame[32] = 100;
    frame[34] = 1;
    memcpy(frame + 36, "\0\3lab", 5);
    uint8_t *ie = frame + 41;
    const unsigned fixed = 41 + 2 + STA_FCS;
    ie[0] = 5;
    ie[1] = 5;
    ie[3] = 3;
    for (unsigned aid = 1; aid <= STA_MAX_AID; ++aid) {
        s.aid = aid;
        ie[4] = (aid / 8 & ~1u) | 1;
        ie[1] = aid >= 2000 ? 4 : 5;
        ie[5] = ie[6] = 0;
        ie[5 + (aid / 8 % 2)] = 1u << (aid % 8);
        assert(sta_receive(&s, frame, fixed + ie[1], now) == STA_IDLE);
        assert(observed_tim.period == 3 && observed_tim.count == 0 && observed_tim.interval_tu == 100);
        assert(observed_tim.group && observed_tim.unicast);
        ie[2] = 2;
        ie[5] = ie[6] = 0;
        assert(sta_receive(&s, frame, fixed + ie[1], now) == STA_IDLE);
        assert(!observed_tim.unicast && !observed_tim.group && observed_tim.count == 2);
        ie[2] = 0;
    }
    assert(tim_callbacks == 2 * STA_MAX_AID);
    s.aid = 1;
    ie[5] = 0xff;
    sta_receive(&s, frame, fixed + 4, now);
    assert(!observed_tim.unicast && observed_tim.group); // AID before bitmap
    unsigned before = tim_callbacks;
    frame[10] ^= 2;
    frame[16] ^= 2;
    sta_receive(&s, frame, fixed + 4, now);
    assert(tim_callbacks == before);
    header(frame, 0x80, all);
    const uint8_t bad[][7] = {
        {5, 3, 0, 1, 0}, {5, 4, 0, 0, 0, 2}, {5, 4, 2, 2, 0, 2},
        {5, 4, 0, 1, 252, 0}, {5, 5, 0, 1, 250, 0, 0},
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        memcpy(ie, bad[i], 7);
        sta_receive(&s, frame, fixed + ie[1], now);
        assert(tim_callbacks == ++before && !observed_tim.period);
    }
    memcpy(ie, "\5\4\0\1\0\2\5\4\0\1\0\2", 12);
    sta_receive(&s, frame, fixed + 10, now); // duplicate TIM
    assert(tim_callbacks == ++before && !observed_tim.period);
    sta_receive(&s, frame, fixed - 2, now); // no TIM
    assert(tim_callbacks == ++before && !observed_tim.period);
    s.aid = 0;
    sta_receive(&s, frame, fixed + 4, now);
    assert(tim_callbacks == ++before && !observed_tim.period);
    puts("PASS  Association IDs, partial TIM bitmaps, group indications and invalid beacons");

    memset(tx, 0xff, sizeof(tx));
    assert(sta_null_data(&s, tx, true) == 28 && tx[0] == 0x48 && tx[1] == 0x11);
    assert(!memcmp(tx + 4, ap, 6) && !memcmp(tx + 10, mac, 6) && !memcmp(tx + 16, ap, 6));
    assert(!memcmp(tx + 22, "\0\0\0\0\0\0", 6));
    assert(sta_null_data(&s, tx, false) == 28 && tx[1] == 1);
    s.phase = STA_SECURING;
    assert(!sta_null_data(&s, tx, true));
    puts("PASS  Power management Null Data direction, addresses and association guard");
}

// Capture frames after lwIP and the actual station encoder have handled them.
static err_t link_output(struct netif *n, struct pbuf *p)
{
    (void)n;
    uint8_t frame[STA_MAX_ETHERNET];
    assert(p->tot_len <= sizeof(frame));
    assert(pbuf_copy_partial(p, frame, p->tot_len, 0) == p->tot_len);
    tx_len = sta_encapsulate(&sta, frame, p->tot_len, tx);
#ifdef CONFIG_CEDARMAC_WDS
    if (sta.wds) {
        assert(tx_len == (size_t)p->tot_len + 28 && tx[0] == 8 && tx[1] == 3);
        assert(!memcmp(tx + 4, ap, 6) && !memcmp(tx + 10, mac, 6));
        assert(!memcmp(tx + 16, frame, 6) && !memcmp(tx + 24, n->hwaddr, 6));
        assert(!memcmp(tx + 30, "\xaa\xaa\x03\0\0\0", 6));
        assert(!memcmp(tx + 36, frame + 12, p->tot_len - 12));
        return ERR_OK;
    }
#endif
    assert(tx_len == (size_t)p->tot_len + 22 && tx[0] == 8 && tx[1] == 1);
    assert(!memcmp(tx + 4, ap, 6) && !memcmp(tx + 10, mac, 6));
    assert(!memcmp(tx + 16, frame, 6) && !memcmp(tx + 24, "\xaa\xaa\x03\0\0\0", 6));
    assert(!memcmp(tx + 30, frame + 12, p->tot_len - 12));
    return ERR_OK;
}

static err_t netif_setup(struct netif *n)
{
    n->name[0] = 's';
    n->name[1] = 't';
    n->mtu = 1500;
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    n->hwaddr_len = 6;
    memcpy(n->hwaddr, mac, 6);
    n->output = etharp_output;
    n->linkoutput = link_output;
    return ERR_OK;
}

static void deliver(struct netif *n, uint8_t *frame, size_t len)
{
    assert(sta_receive(&sta, frame, len, ++now) == STA_DATA);
    struct pbuf *p = pbuf_alloc(PBUF_RAW, eth.len, PBUF_RAM);
    assert(p && pbuf_take(p, eth.bytes, eth.len) == ERR_OK);
    free(eth.bytes);
    tx_len = 0;
    assert(n->input(p, n) == ERR_OK);
}

static void dhcp_reply(struct netif *n, uint8_t type, uint8_t host)
{
    // 802.11, LLC/SNAP, IPv4, UDP, BOOTP/DHCP, FCS
    size_t hdr = 24;
#ifdef CONFIG_CEDARMAC_WDS
    if (sta.wds) {
        hdr = 30;
    }
#endif
    size_t offset = hdr + 8 + 20 + 8;
    assert(tx_len >= offset + 243 + STA_FCS);
    assert(!memcmp(tx + 16, all, 6));
    const uint8_t *llc = tx + hdr;
    assert(llc[6] == 8 && llc[7] == 0 && llc[17] == 17 && llc[29] == 68 && llc[31] == 67);
    assert(tx[offset + 242] == (type == DHCP_OFFER ? DHCP_DISCOVER : DHCP_REQUEST));
    assert(!memcmp(tx + offset + 28, n->hwaddr, 6)); // BOOTP chaddr
    uint8_t frame[30 + 8 + 20 + 8 + sizeof(struct dhcp_msg) + STA_FCS] = {0};
    size_t length = offset + sizeof(struct dhcp_msg) + STA_FCS;
    header(frame, 8, all);
    frame[1] = 2;
    memcpy(frame + 16, router, 6);
    if (hdr == 30) {
        header(frame, 8, mac);
        frame[1] = 3;
        memcpy(frame + 16, n->hwaddr, 6);
        memcpy(frame + 24, router, 6);
    }
    memcpy(frame + hdr, "\xaa\xaa\x03\0\0\0\x08\0", 8);
    uint8_t *ip = frame + hdr + 8;
    uint16_t ip_len = 20 + 8 + sizeof(struct dhcp_msg);
    ip[0] = 0x45;
    ip[2] = ip_len >> 8;
    ip[3] = ip_len & 255;
    ip[8] = 64;
    ip[9] = 17;
    memcpy(ip + 12, "\xc0\x00\x02\x01\xff\xff\xff\xff", 8);
    uint16_t checksum = inet_chksum(ip, 20);
    memcpy(ip + 10, &checksum, 2);
    ip[21] = 67;
    ip[23] = 68;
    ip[24] = (ip_len - 20) >> 8;
    ip[25] = (ip_len - 20) & 255;

    struct dhcp_msg *msg = (void *)(frame + offset);
    msg->op = 2;
    msg->htype = 1;
    msg->hlen = 6;
    memcpy(&msg->xid, tx + offset + 4, 4);
    memcpy(msg->chaddr, n->hwaddr, 6);
    memcpy(&msg->yiaddr, (uint8_t[]){192, 0, 2, host}, 4);
    msg->cookie = lwip_htonl(DHCP_MAGIC_COOKIE);
    uint8_t options[] = {53, 1, type, 54, 4, 192, 0, 2, 1, 1, 4, 255, 255, 255, 0,
                         3, 4, 192, 0, 2, 1, 51, 4, 0, 0, 14, 16, 255};
    memcpy(msg->options, options, sizeof(options));
    deliver(n, frame, length);
}

static u8_t check_echo(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
    (void)pcb;
    assert(addr->addr == lwip_htonl(0xc0000201));
    assert(p->tot_len == 28 && pbuf_get_at(p, 20) == ICMP_ER && pbuf_get_at(p, 27) == 1);
    *(bool *)arg = true;
    pbuf_free(p);
    return 1;
}

static void ping_gateway(struct netif *n)
{
    bool received = false;
    struct raw_pcb *pcb = raw_new(IP_PROTO_ICMP);
    assert(pcb);
    raw_recv(pcb, check_echo, &received);
    struct pbuf *p = pbuf_alloc(PBUF_IP, 8, PBUF_RAM);
    assert(p);
    struct icmp_echo_hdr echo = {.type = ICMP_ECHO, .seqno = lwip_htons(1)};
    echo.chksum = inet_chksum(&echo, sizeof(echo));
    assert(pbuf_take(p, &echo, sizeof(echo)) == ERR_OK);
    assert(raw_sendto(pcb, p, &n->gw) == ERR_OK);
    pbuf_free(p);
    assert(tx_len == 64 && tx[41] == IP_PROTO_ICMP && tx[52] == ICMP_ECHO);
    assert(!memcmp(tx + 16, router, 6) && !memcmp(tx + 48, &n->gw.addr, 4));

    // Simulate the gateway returning the echo. Swapping the IPv4 addresses
    // leaves the IP header checksum unchanged.
    uint8_t reply[64];
    memcpy(reply, tx, sizeof(reply));
    header(reply, 8, mac);
    reply[1] = 2;
    memcpy(reply + 16, router, 6);
    memcpy(reply + 44, &n->gw.addr, 4);
    memcpy(reply + 48, &n->ip_addr.addr, 4);
    echo.type = ICMP_ER;
    echo.chksum = 0;
    echo.chksum = inet_chksum(&echo, sizeof(echo));
    memcpy(reply + 52, &echo, sizeof(echo));
    deliver(n, reply, sizeof(reply));
    assert(received);
    raw_remove(pcb);
    puts("PASS  ICMP echo round trip to the simulated gateway");
}

static void test_network(void)
{
    lwip_init();
    struct netif n = {0};
    assert(netif_add(&n, NULL, NULL, NULL, NULL, netif_setup, ethernet_input));
    netif_set_default(&n);
    netif_set_link_up(&n);
    netif_set_up(&n);
    assert(dhcp_start(&n) == ERR_OK);
    dhcp_reply(&n, DHCP_OFFER, 42);
    dhcp_reply(&n, DHCP_ACK, 42);
    for (unsigned i = 0; i < 150 && !dhcp_supplied_address(&n); ++i) {
        acd_tmr();
    }
    assert(dhcp_supplied_address(&n));
    assert(n.ip_addr.addr == lwip_htonl(0xc000022a));
    assert(n.gw.addr == lwip_htonl(0xc0000201));
    puts("PASS  ESP-IDF lwIP completed DHCP over the in-memory station (192.0.2.42)");

    // A QoS data frame carrying an ARP request from the gateway.
    uint8_t arp[26 + 8 + 28 + STA_FCS] = {0};
    header(arp, 0x88, all);
    arp[1] = 2;
    memcpy(arp + 16, router, 6);
    memcpy(arp + 26, "\xaa\xaa\x03\0\0\0\x08\x06", 8);
    memcpy(arp + 34, "\0\x01\x08\0\x06\x04\0\x01", 8);
    memcpy(arp + 42, router, 6);
    memcpy(arp + 48, &n.gw.addr, 4);
    memcpy(arp + 58, &n.ip_addr.addr, 4);
    deliver(&n, arp, sizeof(arp));
    assert(tx_len >= 64 && !memcmp(tx + 16, router, 6) && tx[31] == 6 && tx[39] == 2);
    arp[1] |= 8; // retry
    assert(sta_receive(&sta, arp, sizeof(arp), now) == STA_IDLE);
    arp[1] = 2;
    arp[24] = 0x80; // unnegotiated A-MSDU
    assert(sta_receive(&sta, arp, sizeof(arp), now) == STA_IDLE);
    puts("PASS  QoS data, ARP reply, duplicate and aggregation handling");
    ping_gateway(&n);

    dhcp_release_and_stop(&n);
    dhcp_cleanup(&n);
    netif_remove(&n);
}

#ifdef CONFIG_CEDARMAC_WDS
static unsigned wired_frames, local_frames;

static void local_rx(sta_ethernet_t packet)
{
    ++local_frames;
    free(packet.bytes);
}

static void wired_rx(void *ctx, const uint8_t *f, size_t len)
{
    assert((f[0] & 1) || !memcmp(f, ctx, 6));
    assert(!memcmp(f + 6, router, 6));
    ++wired_frames;
    eth.bytes = malloc(len);
    assert(eth.bytes);
    eth.len = len;
    memcpy(eth.bytes, f, len);
}

static void bridge_dhcp(void)
{
    cedarmac_wds_config_t cfg = {
        .clients = {{2, 5, 0, 0, 1, 1}, {2, 5, 0, 0, 1, 2}}, .count = 2,
        .receive = wired_rx,
    };
    sta.wds = &cfg;
    sta.deliver = local_rx;
    struct netif lan[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        struct netif *n = lan + i;
        cfg.arg = cfg.clients[i];
        assert(netif_add(n, NULL, NULL, NULL, NULL, netif_setup, ethernet_input));
        memcpy(n->hwaddr, cfg.clients[i], 6);
        netif_set_link_up(n);
        netif_set_up(n);
        assert(dhcp_start(n) == ERR_OK);
        dhcp_reply(n, DHCP_OFFER, 50 + i);
        dhcp_reply(n, DHCP_ACK, 50 + i);
        for (unsigned j = 0; j < 150 && !dhcp_supplied_address(n); ++j) {
            acd_tmr();
        }
    }
    assert(wired_frames == 4 && !local_frames);
    for (unsigned i = 0; i < 2; ++i) {
        assert(dhcp_supplied_address(lan + i));
        assert(lan[i].ip_addr.addr == lwip_htonl(0xc0000232 + i));
        assert(lan[i].gw.addr == lwip_htonl(0xc0000201));
        dhcp_release_and_stop(lan + i);
        dhcp_cleanup(lan + i);
        netif_remove(lan + i);
    }
    puts("PASS  Two lwIP clients behind one four-address station retain independent DHCP leases");

    uint8_t data[STA_MAX_ETHERNET + 1] = {0};
    memcpy(data, all, 6);
    memcpy(data + 6, cfg.clients[0], 6);
    data[12] = 8;
    assert(sta_encapsulate(&sta, data, STA_MAX_ETHERNET, tx) == STA_MAX_ETHERNET + 28);
#ifdef CONFIG_CEDARMAC_STA_WMM
    ht_link_t orig = sta.ht;
    sta.ht.mcs = 255;
    sta.ht.edca[WMM_VOICE] = (wmm_edca_t){2, 2, 3};
    data[14] = 0x45;
    data[15] = 6 << 5;
    assert(sta_encapsulate(&sta, data, STA_MAX_ETHERNET, tx) == STA_MAX_ETHERNET + 30);
    assert(!memcmp(tx + 24, cfg.clients[0], 6) && tx[30] == 6 && !tx[31]);
    data[14] = data[15] = 0;
    sta.ht = orig;
#endif
    assert(!sta_encapsulate(&sta, data, sizeof(data), tx));
    assert(!sta_encapsulate(&sta, data, 13, tx));
    for (unsigned i = 0; i < 4; ++i) {
        unsigned type = (unsigned[]){0x888e, 0x8100, 0x88a8, 42}[i];
        data[12] = type >> 8;
        data[13] = type;
        assert(!sta_encapsulate(&sta, data, 64, tx));
    }
    data[12] = 8;
    data[13] = 0;
    memcpy(data, cfg.clients[1], 6);
    assert(!sta_encapsulate(&sta, data, 64, tx));
    memcpy(data, all, 6);
    data[11] = 3;
    assert(!sta_encapsulate(&sta, data, 64, tx));
    memcpy(data + 6, mac, 6);
    assert(sta_encapsulate(&sta, data, 64, tx) == 92 && !memcmp(tx + 24, mac, 6));
    puts("PASS  WDS uplink enforces MTU, registered sources and local Ethernet boundaries");

    uint8_t frame[64] = {0x88, 3};
    header(frame, 0x88, mac);
    memcpy(frame + 16, all, 6);
    memcpy(frame + 24, router, 6);
    frame[30] = 3;
    memcpy(frame + 32, "\xaa\xaa\x03\0\0\0\x08\0", 8);
    for (size_t i = 0; i < 32 + 8 + STA_FCS; ++i) {
        assert(sta_receive(&sta, frame, i, ++now) == STA_IDLE);
    }
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_DATA);
    assert(wired_frames == 5 && local_frames == 1);
    free(eth.bytes);
    frame[1] |= 8;
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_IDLE);
    frame[30] = 4; // same sequence on another TID
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_DATA);
    free(eth.bytes);
    frame[1] = 3;
    memcpy(frame + 24, cfg.clients[1], 6);
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_IDLE);
    memcpy(frame + 24, router, 6);
    memcpy(frame + 16, router, 6);
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_IDLE);
    memcpy(frame + 16, all, 6);
    frame[10] ^= 2;
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_IDLE);
    frame[10] ^= 2;
    memcpy(frame + 4, all, 6);
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_IDLE);
    memcpy(frame + 4, mac, 6);
    memcpy(frame + 16, cfg.clients[0], 6);
    frame[38] = 0x88;
    frame[39] = 0x8e;
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_IDLE);
    sta.wds = NULL;
    frame[38] = 8;
    frame[39] = 0;
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_IDLE);
    assert(wired_frames == 6 && local_frames == 2);
    puts("PASS  WDS broadcast delivery, retry filtering, peer checks and reflection suppression");

    sta.wds = &cfg;
    // Some APs distribute group traffic over their three-address BSS.
    header(frame, 8, all);
    frame[1] = 2;
    memcpy(frame + 16, router, 6);
    memcpy(frame + 24, "\xaa\xaa\x03\0\0\0\x08\x06", 8);
    assert(sta_receive(&sta, frame, sizeof(frame), ++now) == STA_DATA);
    assert(wired_frames == 7 && local_frames == 3);
    free(eth.bytes);

    uint8_t aggregate[32 + 24 + 22 + STA_FCS] = {0};
    header(aggregate, 0x88, mac);
    aggregate[1] = 3;
    memcpy(aggregate + 24, router, 6);
    aggregate[30] = 0x80;
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t *sub = aggregate + 32 + 24 * i;
        memcpy(sub, i ? cfg.clients[1] : mac, 6);
        memcpy(sub + 6, router, 6);
        sub[13] = 8;
        memcpy(sub + 14, frame + 24, 8);
    }
    uint8_t saved = sta.ht.mcs;
    sta.ht.mcs = 1;
    aggregate[56 + 5] = 3; // unknown last destination invalidates both
    assert(sta_receive(&sta, aggregate, sizeof(aggregate), ++now) == STA_IDLE);
    assert(wired_frames == 7 && local_frames == 3);
    aggregate[56 + 5] = 2;
    assert(sta_receive(&sta, aggregate, sizeof(aggregate), ++now) == STA_DATA);
    assert(wired_frames == 8 && local_frames == 4);
    free(eth.bytes);
    eth = (sta_ethernet_t){0};
    sta.ht.mcs = saved;
    sta.wds = NULL;
    sta.deliver = capture;
    puts("PASS  WDS handles three-address groups and validates mixed A-MSDUs before delivery");
}
#endif

static void data_frames(void)
{
    station_t s = sta;
    s.deliver = capture;
    uint8_t network[STA_MAX_ETHERNET + 1] = {0};
    memcpy(network, router, 6);
    memcpy(network + 6, mac, 6);
    network[12] = 8;
    for (size_t i = 14; i < sizeof(network); ++i) {
        network[i] = i;
    }
    uint8_t storage[STA_MAX_TX + 2];
    uint8_t *wire = storage + 1; // byte alignment only
    for (unsigned qos = 0; qos <= 1; ++qos) {
        s.ht.mcs = qos ? 255 : 0;
        unsigned header_len = 24 + 2 * qos;
        for (size_t len = 14; len <= STA_MAX_ETHERNET; ++len) {
            memset(storage, 0x5a, sizeof(storage));
            size_t n = sta_encapsulate(&s, network, len, wire);
            assert(n == len + 22 + 2 * qos && wire[0] == (qos ? 0x88 : 8) && wire[1] == 1);
            assert(storage[0] == 0x5a && wire[n] == 0x5a);
            assert(!memcmp(wire + n - 4, "\0\0\0\0", 4));
            assert(!memcmp(wire + header_len + 6, network + 12, len - 12));
            assert(!memcmp(wire + 4, ap, 6) && !memcmp(wire + 10, mac, 6));
            assert(!memcmp(wire + 16, router, 6));
            // Return the same body from a host behind the access point.
            wire[1] = 2;
            memcpy(wire + 4, mac, 6);
            memcpy(wire + 10, ap, 6);
            assert(sta_receive(&s, wire, n, now) == STA_DATA);
            assert(eth.len == len && !memcmp(eth.bytes, mac, 6) && !memcmp(eth.bytes + 6, router, 6));
            assert(!memcmp(eth.bytes + 12, network + 12, len - 12));
            free(eth.bytes);
            eth.bytes = NULL;
            wire[1] |= 8;
            assert(sta_receive(&s, wire, n, now) == STA_IDLE && !eth.bytes);
        }
        size_t n = STA_MAX_ETHERNET + 22 + 2 * qos;
        wire[1] = 2;
        assert(sta_receive(&s, wire, n + 1, now) == STA_IDLE && !eth.bytes);
        wire[16] |= 1;
        assert(sta_receive(&s, wire, n, now) == STA_IDLE && !eth.bytes);
        wire[16] &= ~1;
        wire[header_len + 6] = 0x88;
        wire[header_len + 7] = 0x8e;
        assert(sta_receive(&s, wire, n, now) == STA_IDLE && !eth.bytes);
    }
    network[12] = 0x88;
    network[13] = 0x8e;
    assert(!sta_encapsulate(&s, network, 40, wire));
    network[12] = 8;
    network[6] ^= 2;
    assert(!sta_encapsulate(&s, network, 40, wire));
    puts("PASS  Legacy and QoS Ethernet round trips at every MTU length, retries and EAPOL isolation");
}

static void test_disconnect(void)
{
    uint8_t frame[STA_MAX_ETHERNET] = {0};
    memcpy(frame + 6, mac, 6);
    assert(sta_encapsulate(&sta, frame, 13, tx) == 0);
    assert(sta_encapsulate(&sta, frame, sizeof(frame) + 1, tx) == 0);
    assert(sta_encapsulate(&sta, frame, sizeof(frame), tx) == 1536);
    station_t lost = sta;
    assert(sta_tick(&lost, lost.deadline_ms) == STA_DISCONNECTED);
    assert(lost.tx_epoch != sta.tx_epoch);
    assert(sta_tick(&lost, lost.deadline_ms) == STA_TUNE);
    uint8_t disassoc[30] = {0};
    header(disassoc, 0xa0, mac);
    disassoc[24] = 8;
    assert(sta_receive(&sta, disassoc, sizeof(disassoc), now) == STA_DISCONNECTED);
    assert(sta.phase == STA_SCANNING && sta.reason == 8);
    assert(sta.tx_epoch == lost.tx_epoch);
    assert(!sta_encapsulate(&sta, frame, sizeof(frame), tx));
    puts("PASS  MTU limits, link timeout and disconnect");
}

static bool control(const uint8_t *frame, size_t len)
{
    assert(!tx_len && len <= sizeof(tx));
    tx_len = len;
    memcpy(tx, frame, len);
    return true;
}

static void ht_association(void)
{
    uint8_t tags[2 * sizeof(ht_ies)];
    memcpy(tags, ht_ies, sizeof(ht_ies));
    memcpy(tags + sizeof(ht_ies), ht_ies, sizeof(ht_ies));
    for (size_t len = 0; len <= sizeof(tags); ++len) {
        assert(!!ht_parse(tags, len, 13).mcs == (len == sizeof(ht_ies)));
    }
    assert(!ht_parse(tags, sizeof(ht_ies), 6).mcs);
    for (unsigned primary = 1; primary <= 13; ++primary) {
        tags[30] = primary;
        for (unsigned op = 0; op < 8; ++op) {
            tags[31] = op;
            ht_link_t ht = ht_parse(tags, sizeof(ht_ies), primary);
            bool above = op == 5 && primary <= 9;
            bool below = op == 7 && primary >= 5;
            assert(ht.secondary == (above ? 1 : below ? 3 : 0));
            assert(ht_center(primary, ht.secondary) == primary + (above ? 2 : below ? -2 : 0));
            assert(ht_phy_mode(ht.secondary) == (above ? 2 : below ? 3 : 0));
        }
    }
    tags[2] &= ~2;
    assert(ht_parse(tags, sizeof(ht_ies), 13).secondary == 0);
    const uint8_t invalid[][2] = {
        {0, 44}, {1, 25}, {5, 0}, {28, 60}, {37, 1}, {52, 222}, {59, 0},
        {66, 0x13}, {66, 1}, {66, 0x23}, {67, 0x24}, {67, 0xf4},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        memcpy(tags, ht_ies, sizeof(ht_ies));
        tags[invalid[i][0]] = invalid[i][1];
        assert(!ht_parse(tags, sizeof(ht_ies), 13).mcs);
    }
    assert(sta_init(&sta, mac, "lab", 13));
    sta.ht_enabled = true;
    sta.submit = control;
    assert(sta_tick(&sta, now) == STA_TUNE);
    uint8_t beacon[41 + sizeof(ht_ies) + STA_FCS] = {0};
    header(beacon, 0x80, all);
    beacon[34] = 1;
    memcpy(beacon + 36, "\0\3lab", 5);
    memcpy(beacon + 41, ht_ies, sizeof(ht_ies));
    beacon[41 + 5] = 0x3f;
    station_t wide = sta;
    wide.allow_ht40 = wide.allow_sgi = true;
    assert(sta_receive(&wide, beacon, sizeof(beacon), now) == STA_FOUND);
    assert(wide.ht.secondary == 3 && wide.ht.short20 && wide.ht.short40);
    assert(ht_request(tx, &wide.ht) == HT_REQUEST_LEN && tx[2] == 0x6e);
    wide.phase = STA_ASSOCIATING;
    wide.attempts = 1;
    assert(sta_receive(&sta, beacon, sizeof(beacon), now) == STA_FOUND);
    assert(sta.ht.mcs == 0x3f && sta_tick(&sta, now) == STA_SEND_REQUEST);
    uint8_t frame[30 + sizeof(ht_ies) + STA_FCS] = {0};
    header(frame, 0xb0, mac);
    frame[26] = 2;
    assert(sta_receive(&sta, frame, 30 + STA_FCS, now) == STA_IDLE);
    assert(sta_tick(&sta, now) == STA_SEND_REQUEST);
    assert(sta_request(&sta, tx) == 53 + HT_REQUEST_LEN);
    assert(!memcmp(tx + 49, "\x2d\x1a\x0c\x00\x1c\xff", 6));
    assert(!memcmp(tx + 77, "\xdd\x07\x00\x50\xf2\x02\x00\x01\x00", 9));
    header(frame, 0x10, mac);
    frame[26] = 17;
    station_t rejected = sta;
    assert(sta_receive(&rejected, frame, 34, now) == STA_REJECTED);
    assert(sta_tick(&rejected, now) == STA_TUNE);
    assert(sta_receive(&rejected, beacon, sizeof(beacon), now + 2000) == STA_FOUND);
    assert(!rejected.ht.mcs);
    station_t retry = wide;
    assert(sta_receive(&retry, frame, 34, now) == STA_REJECTED);
    assert(sta_tick(&retry, now) == STA_TUNE);
    station_t later = retry;
    assert(sta_receive(&retry, beacon, sizeof(beacon), now + 2000) == STA_FOUND);
    assert(retry.ht.mcs && retry.ht.short20 && !retry.ht.secondary && !retry.ht.short40);
    assert(sta_receive(&later, beacon, sizeof(beacon), now + 60000) == STA_FOUND);
    assert(later.ht.secondary == 3 && later.ht.short40);
    retry.phase = STA_ASSOCIATING;
    retry.attempts = 1;
    assert(sta_receive(&retry, frame, 34, now + 3000) == STA_REJECTED);
    assert(sta_tick(&retry, now + 3000) == STA_TUNE);
    assert(sta_receive(&retry, beacon, sizeof(beacon), now + 5000) == STA_FOUND && !retry.ht.mcs);
    puts("PASS  HT40 association retries HT20 before legacy and allows wide joins after cooldown");
    frame[26] = 0;
    station_t fallback = sta;
    assert(sta_receive(&fallback, frame, 34, now) == STA_CONNECTED);
    assert(!fallback.ht.mcs);
    memcpy(frame + 30, ht_ies, sizeof(ht_ies));
    frame[30 + 5] = 0x8f;
    station_t narrower = wide;
    frame[30 + 31] = 0; // 40 MHz no longer permitted in the response
    assert(sta_receive(&narrower, frame, sizeof(frame), now) == STA_CONNECTED);
    assert(!narrower.ht.secondary && narrower.ht.short20 && !narrower.ht.short40);
    frame[30 + 31] = 7;
    assert(sta_receive(&wide, frame, sizeof(frame), now) == STA_CONNECTED);
    assert(wide.ht.secondary == 3 && wide.ht.short40);
    station_t lost = wide;
    assert(sta_tick(&lost, lost.deadline_ms) == STA_DISCONNECTED);
    assert(sta_tick(&lost, lost.deadline_ms) == STA_TUNE);
    assert(sta_receive(&lost, beacon, sizeof(beacon), lost.deadline_ms) == STA_FOUND);
    assert(lost.ht.mcs && !lost.ht.secondary);
    beacon[41 + 66] = 4; // updated WMM best effort AIFSN
    assert(sta_receive(&wide, beacon, sizeof(beacon), now) == STA_IDLE);
    assert(wide.ht.edca[WMM_BEST_EFFORT].aifsn == 4);
    assert(wide.ht.edca[WMM_BACKGROUND].aifsn == 7);
    assert(wide.ht.edca[WMM_VIDEO].cw_min == 3 && wide.ht.edca[WMM_VOICE].cw_max == 3);
    beacon[41 + 70] |= 0x10; // admission required for video
    beacon[41 + 75] = 0xb2; // voice CW exceeds the hardware limit
    assert(sta_receive(&wide, beacon, sizeof(beacon), now) == STA_IDLE);
    assert(!wide.ht.edca[WMM_VIDEO].aifsn && !wide.ht.edca[WMM_VOICE].aifsn);
    assert(wide.ht.edca[WMM_BEST_EFFORT].aifsn == 4 && wide.ht.edca[WMM_BACKGROUND].aifsn == 7);
    puts("PASS  Per-category WMM updates and fallback when admission or large CW is required");
    beacon[41 + 31] = 0;
    station_t reduced = wide;
    assert(sta_receive(&wide, beacon, sizeof(beacon), now) == STA_IDLE);
    assert(sta_tx_paused(&wide, now) && sta_tick(&wide, now) == STA_SWITCH_CHANNEL);
    assert(sta_receive(&wide, beacon, sizeof(beacon), now + 1) == STA_IDLE);
    assert(wide.csa.due_ms == now);
    assert(sta_switched(&wide, true, now + 2) == STA_IDLE && !wide.ht.secondary && !wide.ht.short40);
    assert(wide.channel == reduced.channel && wide.aid == reduced.aid && wide.tx_epoch == reduced.tx_epoch);
    assert(sta_tx_paused(&wide, now + 2));
    assert(sta_receive(&wide, beacon, sizeof(beacon), now + 100) == STA_IDLE);
    assert(!sta_tx_paused(&wide, now + 100) && wide.phase == STA_ASSOCIATED);
    beacon[41 + 5] = 0;
    assert(sta_receive(&reduced, beacon, sizeof(beacon), now) == STA_DISCONNECTED);
    assert(!reduced.ht.secondary);
    puts("PASS  HT40 channel pairs, guard interval, WMM updates and AP bandwidth withdrawal");
    assert(sta_receive(&sta, frame, sizeof(frame), now) == STA_CONNECTED);
    wmm_edca_t be = sta.ht.edca[WMM_BEST_EFFORT];
    assert(sta.ht.mcs == 15 && be.aifsn == 3 && be.cw_min == 4 && be.cw_max == 10);
    uint8_t payload[STA_MAX_ETHERNET] = {0};
    memcpy(payload + 6, mac, 6);
    assert(sta_encapsulate(&sta, payload, sizeof(payload), tx) == 1538);
    assert(tx[0] == 0x88 && tx[1] == 1 && !memcmp(tx + 24, "\0\0\xaa\xaa\3", 5));
#ifdef CONFIG_CEDARMAC_STA_WMM
    for (unsigned tid = 0; tid < 8; ++tid) {
        // VLAN PCP overrides the inner IPv4 traffic class.
        payload[12] = 0x81;
        payload[13] = 0;
        payload[14] = tid << 5;
        payload[16] = 8;
        payload[18] = 0x45;
        payload[19] = (7 - tid) << 5;
        assert(sta_encapsulate(&sta, payload, sizeof(payload), tx) == 1538 && tx[24] == tid);
        payload[12] = 0x86;
        payload[13] = 0xdd;
        payload[14] = 0x60 | (tid << 1);
        assert(sta_encapsulate(&sta, payload, sizeof(payload), tx) == 1538 && tx[24] == tid);
    }
    sta.ht.edca[WMM_VOICE].aifsn = 0;
    assert(sta_encapsulate(&sta, payload, sizeof(payload), tx) == 1538 && !tx[24]);
    puts("PASS  Station VLAN and IPv6 priority, voice admission fallback and QoS header offsets");
#endif

    tx_len = 0;
    header(frame, 0xd0, mac);
    memcpy(frame + 24, "\3\0\x77\x16\1\0\0\0\0", 9);
    assert(sta_receive(&sta, frame, 36, now) == STA_IDLE && !tx_len);
    assert(sta_receive(&sta, frame, 37, now) == STA_IDLE);
    assert(tx_len == 37 && tx[0] == 0xd0 && !memcmp(tx + 4, ap, 6));
    assert(!memcmp(tx + 24, "\3\1\x77\x25\0\x16\0\0\0", 9));
    assert(sta_tick(&sta, sta.deadline_ms) == STA_DISCONNECTED && !sta.ht.mcs);
    puts("PASS  HT20 and WMM negotiation, legacy fallback, QoS MTU and ADDBA decline");
}

int main(void)
{
    scan_fallback();
    join();
    power_frames();
    data_frames();
    sta.deliver = capture;
    test_network();
#ifdef CONFIG_CEDARMAC_WDS
    bridge_dhcp();
#endif
    test_disconnect();
    ht_association();
}
