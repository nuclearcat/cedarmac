// SPDX-License-Identifier: MIT
// Two ad-hoc MACs and two ESP-IDF lwIP netifs. No sockets or real radio.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dot11.h"
#include "ibss.h"
#include "tx_control.h"
#include "tx_dma.h"
#include "lwip/etharp.h"
#include "lwip/inet_chksum.h"
#include "lwip/init.h"
#include "lwip/prot/icmp.h"
#include "lwip/raw.h"
#include "netif/ethernet.h"

static const uint8_t a[6] = {2, 0, 1, 2, 3, 4};
static const uint8_t b[6] = {2, 0, 5, 6, 7, 8};
static const uint8_t seed[6] = {7, 0, 0, 0, 0, 9};
static const cedarmac_ibss_config_t lab = {
    .ssid = {'l','a','b'}, .ssid_len = 3, .channel = 6, .create = true,
};
static const int64_t base = 5000 + IBSS_SURVEY_US;
static const int64_t period = IBSS_BEACON_TU * 1024;

unsigned lwip_port_rand(void) { return 17; }

static void listen(ibss_t *s, const uint8_t *mac)
{
    cedarmac_ibss_config_t c = lab;
    c.create = false;
    assert(ibss_init(s, &c, mac, NULL, 5000));
    assert(!ibss_deadline(s));
}

static size_t create(ibss_t *s, const uint8_t *mac, uint8_t *beacon)
{
    assert(ibss_init(s, &lab, mac, seed, 5000));
    assert(ibss_deadline(s) == base);
    ibss_tick(s, base - 1, 0);
    assert(!s->status.active && !ibss_control(s, base - 1, beacon));
    ibss_tick(s, base, 10);
    assert(s->status.active && s->status.created);
    assert(s->status.bssid[0] == 6 && !memcmp(s->status.bssid + 1, seed + 1, 5));
    assert(ibss_deadline(s) == base + 200);
    assert(!ibss_control(s, base + 199, beacon));
    size_t n = ibss_control(s, base + 200, beacon);
    assert(n == 71 && beacon[0] == FC_BEACON && !beacon[1]);
    assert(is_broadcast(beacon + RA) && same(beacon + TA, mac));
    assert(same(beacon + ADDR3, s->status.bssid));
    assert(le16(beacon + 24) == 200 && le16(beacon + 32) == 100);
    assert(le16(beacon + 34) == 2 && !memcmp(beacon + 36, "\0\3lab", 5));
    assert(!ibss_control(s, base + 201, beacon));
    assert(ibss_deadline(s) == base + period);
    return n;
}

static void observe(ibss_t *s, const uint8_t *frame, size_t len, int64_t now)
{
    sta_ethernet_t eth = ibss_receive(s, frame, len, now);
    assert(!eth.bytes && !eth.len);
}

static void admission(void)
{
    ibss_t s, t;
    uint8_t f[STA_MAX_TX];
    for (unsigned i = 0; i < 8; ++i) {
        cedarmac_ibss_config_t c = lab;
        switch (i) {
        case 0: c.channel = 0; break;
        case 1: c.channel = 12; break;
        case 2: c.ssid_len = 0; break;
        case 3: c.ssid_len = 33; break;
        case 4: c.bssid[0] = 3; break;
        case 5: c.bssid[0] = 4; break;
        case 6: memcpy(c.bssid, a, 6); break;
        case 7: c.bssid[1] = 1; break;
        }
        assert(!ibss_init(&s, &c, a, seed, 0));
    }
    assert(!ibss_init(&s, &lab, a, NULL, 0));
    assert(ibss_init(&s, &lab, a, a, 0) && !same(s.candidate, a));
    size_t n = create(&s, a, f);
    listen(&t, b);
    for (size_t len = 0; len < n; ++len) {
        // A truncation exactly after all required IEs is a valid beacon.
        if (len == n - 9 || len == n - 6) {
            continue;
        }
        observe(&t, f, len, base + 200);
        assert(!t.status.active);
    }
    // Reject ESS, privacy, fragments, protected data flags, wrong channel
    // or name, unsupported basic rates, a nonzero ATIM and a false BSSID.
    const uint8_t bad[][2] = {{34, 1}, {34, 16}, {22, 1}, {1, 64}, {1, 4},
                              {53, 1}, {40, 1}, {43, 1}, {56, 1}, {16, 1}};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        f[bad[i][0]] ^= bad[i][1];
        observe(&t, f, n, base + 200);
        assert(!t.status.active);
        f[bad[i][0]] ^= bad[i][1];
    }
    memcpy(f + n - 4, (uint8_t[]){48, 0}, 2);
    observe(&t, f, n + 2, base + 200);
    assert(!t.status.active);
    memcpy(f + n - 4, f + 36, 5);
    observe(&t, f, n + 5, base + 200);
    assert(!t.status.active);
    cedarmac_ibss_config_t c = lab;
    memcpy(c.bssid, s.status.bssid, 6);
    c.bssid[5] ^= 1;
    assert(ibss_init(&t, &c, b, NULL, 5000));
    observe(&t, f, n, base - 100);
    assert(!t.status.active);
    ibss_tick(&t, base, 0);
    assert(t.status.created && same(t.status.bssid, c.bssid));
    assert(ibss_init(&t, &lab, b, seed, 5000));
    observe(&t, f, n, base - 100);
    ibss_tick(&t, base, 0);
    assert(t.status.active && !t.status.created && t.status.peers == 1);
    assert(!ibss_control(&t, base, f));
    puts("PASS  IBSS listen-before-create, BSSID pinning, required elements and open-network admission");
}

static void timing(void)
{
    ibss_t s, t;
    uint8_t f[STA_MAX_TX];
    size_t n = create(&s, a, f);
    listen(&t, b);
    observe(&t, f, n, base + 300);
    assert(t.status.active && !t.status.created && t.status.peers == 1);
    assert(ibss_status(&t, base + 350).tsf_us == 250);
    assert(ibss_deadline(&t) == base + period + 100);
    int64_t edge = base + period;
    ibss_tick(&s, edge, 15);
    ibss_tick(&t, edge + 100, 50);
    assert(ibss_control(&s, edge + 300, f) == n);
    observe(&t, f, n, edge + 310);
    assert(t.status.suppressed == 1 && !ibss_control(&t, edge + 1200, f));
    assert(t.status.clock_updates == 1 && ibss_status(&t, edge + 310).tsf_us == (uint64_t)period + 300);
    assert(ibss_deadline(&t) == edge + period + 10);
    observe(&t, f, n, edge + 2000);
    assert(t.status.clock_updates == 1 && ibss_status(&t, edge + 2000).tsf_us == (uint64_t)period + 1990);
    int64_t last = edge + 2000;
    ibss_tick(&t, last + 5 * period, 0);
    assert(ibss_control(&t, last + 5 * period, f) == n);
    assert(!ibss_control(&t, last + 5 * period, f));
    observe(&s, f, n, last + 5 * period);
    assert(s.status.peers == 1);
    ibss_tick(&t, last + IBSS_PEER_US, 0);
    assert(!t.status.active && !t.status.peers && !ibss_deadline(&t));
    assert(!ibss_control(&t, last + IBSS_PEER_US, f));
    ibss_tick(&s, last + 2 * IBSS_PEER_US, 0);
    assert(s.status.active && !s.status.peers);
    assert(ibss_control(&s, last + 2 * IBSS_PEER_US, f) == n);
    observe(&t, f, n, last + 2 * IBSS_PEER_US);
    assert(t.status.active && t.generation == 3 && t.status.peers == 1);
    puts("PASS  IBSS TSF correction, beacon contention, delayed wake, peer loss and reacquisition");
}

static void probes(void)
{
    uint8_t req[HEADER + 5 + 3 + STA_FCS] = {FC_PROBE_REQ};
    memset(req + RA, 255, 6);
    memcpy(req + TA, b, 6);
    memset(req + ADDR3, 255, 6);
    memcpy(req + HEADER, "\x00\x03lab\x01\x01\x82", 8);
    ibss_t s, t;
    uint8_t f[STA_MAX_TX];
    size_t n = create(&s, a, f);
    listen(&t, b);
    observe(&t, f, n, base + 400);
    int64_t at = base + 1000;
    req[26] ^= 1;
    observe(&s, req, sizeof(req), at);
    assert(!ibss_control(&s, at, f));
    req[26] ^= 1;
    observe(&s, req, sizeof(req), at);
    assert(ibss_control(&s, at, f) == n && f[0] == FC_PROBE_RESP && same(f + 4, b));
    assert(!ibss_control(&s, at, f));
    observe(&t, f, n, at);
    assert(t.status.clock_updates == 1 && t.status.beacons_rx == 1);
    memcpy(req + TA, a, 6);
    observe(&t, req, sizeof(req), at);
    assert(!ibss_control(&t, at, f)); // Only the last beacon sender answers.
    memcpy(req + TA, b, 6);
    memcpy(req + HEADER, "\x00\x00\x01\x01\x82", 5);
    observe(&s, req, sizeof(req) - 3, at);
    assert(ibss_control(&s, at, f) == n && f[0] == FC_PROBE_RESP);
    observe(&s, req, sizeof(req) - 3, at);
    assert(!ibss_control(&s, at + 10000, f));
    puts("PASS  IBSS directed and wildcard probes, bounded reply lifetime and timestamp updates");
}

static void radio(void)
{
    static wmac_t registers;
    tx_dma_t dma = {0};
    tx_completion_t done;
    ht_link_t legacy = {0};
    ibss_t s;
    _Alignas(4) uint8_t f[STA_MAX_TX];
    size_t n = create(&s, a, f);
    wmac_filter(&registers, a, s.status.bssid);
    assert(WMAC_REG(&registers, 0) == 6 && WMAC_REG(&registers, 4) == 0x0900);
    assert(WMAC_REG(&registers, 0x40) == 0x02010002);
    tx_frame_t frame = {.payload = f, .len = n, .rate = TX_CCK_1};
    assert(tx_dma_start(&registers, &dma, TXQ_CTRL, &frame, &legacy, 0, 0));
    assert(!(WMAC_REG(&registers, 0xd20) & (1u << 24)));
    WMAC_REG(&registers, 0xcc8) = 1;
    assert(tx_dma_finish(&registers, &dma, TXQ_CTRL, tx_dma_events(&registers), &done));
    assert(ibss_tx_complete(&s, f, s.generation, 0, done.pmd, false) == TX_ACKED);
    assert(s.status.beacons_tx == 1 && !s.status.unicast_acked);
    uint8_t eth[64] = {[12] = 8};
    memcpy(eth, b, 6);
    memcpy(eth + 6, a, 6);
    frame.len = ibss_encapsulate(&s, eth, sizeof(eth), f);
    for (unsigned i = 0; i <= TX_RETRY_LIMIT; ++i) {
        assert(tx_dma_start(&registers, &dma, TXQ_DATA, &frame, &legacy, i, 0));
        assert((WMAC_REG(&registers, 0xd10) & (1u << 24)) && !!(f[1] & RETRY) == !!i);
        assert(le16(f + SEQUENCE) == 16);
        WMAC_REG(&registers, 0xcc8) = 4;
        WMAC_REG(&registers, 0x11f8) = 0x5000;
        assert(tx_dma_finish(&registers, &dma, TXQ_DATA, tx_dma_events(&registers), &done));
        assert(ibss_tx_complete(&s, f, s.generation, i, done.pmd, false) ==
               (i < TX_RETRY_LIMIT ? TX_RETRY : TX_FAILED));
    }
    assert(s.status.unicast_failed == 1 && !s.status.unicast_acked);
    assert(ibss_tx_complete(&s, f, s.generation, 0, 0, false) == TX_ACKED);
    assert(ibss_tx_complete(&s, f, s.generation - 1, 0, 0, false) == TX_FAILED);
    assert(ibss_tx_complete(&s, f, s.generation - 1, 0, 0x5000, true) == TX_FAILED);
    memset(eth, 255, 6);
    frame.len = ibss_encapsulate(&s, eth, sizeof(eth), f);
    assert(tx_dma_start(&registers, &dma, TXQ_DATA, &frame, &legacy, 0, 0));
    assert(!(WMAC_REG(&registers, 0xd10) & (1u << 24)));
    assert(ibss_tx_complete(&s, f, s.generation, 0, 0x5000, false) == TX_FAILED);
    assert(s.status.unicast_failed == 1 && s.status.unicast_acked == 1);
    puts("PASS  IBSS host register test for BSSID filtering, DMA ACK selection, retries and stale completions");
}

static void data(void)
{
    ibss_t s, t;
    uint8_t f[STA_MAX_TX];
    size_t n = create(&s, a, f);
    listen(&t, b);
    uint8_t ethernet[STA_MAX_ETHERNET + 1] = {0};
    memcpy(ethernet, b, 6);
    memcpy(ethernet + 6, a, 6);
    ethernet[12] = 8;
    for (unsigned i = 14; i < sizeof(ethernet); ++i) {
        ethernet[i] = i;
    }
    assert(!ibss_encapsulate(&t, ethernet, 14, f));
    observe(&t, f, n, base + 200);
    assert(!ibss_encapsulate(&t, ethernet, 14, f));
    assert(!ibss_encapsulate(&s, ethernet, 13, f));
    assert(!ibss_encapsulate(&s, ethernet, sizeof(ethernet), f));
    ethernet[12] = 0x88;
    ethernet[13] = 0x8e;
    assert(!ibss_encapsulate(&s, ethernet, 64, f));
    ethernet[12] = 8;
    ethernet[13] = 0;
    tx_sequences_t numbers = {0};
    int64_t now = base + 250;
    for (size_t len = 14; len <= STA_MAX_ETHERNET; ++len) {
        n = ibss_encapsulate(&s, ethernet, len, f);
        assert(n == len + 22 && f[0] == FC_DATA && f[1] == 0);
        assert(same(f + RA, b) && same(f + TA, a) && same(f + ADDR3, t.status.bssid));
        assert(!memcmp(f + 24, "\xaa\xaa\x03\0\0\0", 6));
        tx_sequence(f, &numbers, 0);
        sta_ethernet_t eth = ibss_receive(&t, f, n, ++now);
        assert(eth.bytes && eth.len == len && !memcmp(eth.bytes, ethernet, len));
        free(eth.bytes);
        tx_sequence(f, &numbers, 1);
        observe(&t, f, n, ++now);
    }
    assert(t.status.duplicates == STA_MAX_ETHERNET - 13 && t.status.data_rx == t.status.duplicates);
    f[1] = 0;
    for (size_t len = 0; len < HEADER + 8 + STA_FCS; ++len) {
        observe(&t, f, len, ++now);
    }
    const uint8_t changes[][2] = {{1, 1}, {1, 2}, {1, 4}, {1, 64}, {1, 128}, {4, 2},
                                  {10, 1}, {16, 4}, {22, 1}, {24, 1}, {30, 8}};
    for (unsigned i = 0; i < sizeof(changes) / sizeof(*changes); ++i) {
        f[changes[i][0]] ^= changes[i][1];
        observe(&t, f, n, ++now);
        f[changes[i][0]] ^= changes[i][1];
    }
    assert(t.status.peers == 1);
    // Distinct QoS streams and senders can legitimately reuse a sequence.
    memmove(f + 26, f + 24, n - 24);
    n += 2;
    f[0] = FC_QOS_DATA;
    f[1] = RETRY;
    put16(f + 24, 5);
    sta_ethernet_t p = ibss_receive(&t, f, n, ++now);
    assert(p.len == STA_MAX_ETHERNET);
    free(p.bytes);
    observe(&t, f, n, ++now);
    f[24] = 0x85;
    observe(&t, f, n, ++now);
    f[24] = 5;
    for (unsigned i = 0; i < IBSS_PEERS; ++i) {
        f[TA + 5] = 10 + i;
        p = ibss_receive(&t, f, n, ++now);
        assert(!!p.bytes == (i + 1 < IBSS_PEERS));
        free(p.bytes);
    }
    assert(t.status.peers == IBSS_PEERS);
    ibss_tick(&t, now + IBSS_PEER_US - 3, 0);
    assert(t.status.peers == 2);
    p = ibss_receive(&t, f, n, now + IBSS_PEER_US - 2);
    assert(p.len == STA_MAX_ETHERNET);
    free(p.bytes);
    puts("PASS  IBSS MTUs, frame boundaries, network separation, retry streams and peer expiry");
}

typedef struct {
    ibss_t radio;
    tx_sequences_t sequence;
    struct netif iface;
    unsigned replies;
} node_t;

static node_t nodes[2];
static struct {
    node_t *to;
    size_t length;
    uint8_t frame[STA_MAX_TX];
} pending[16];
static unsigned head, tail, arp;
static int64_t now;

static err_t output(struct netif *iface, struct pbuf *p)
{
    node_t *node = iface->state;
    uint8_t eth[STA_MAX_ETHERNET];
    assert(p->tot_len <= sizeof(eth));
    assert(pbuf_copy_partial(p, eth, p->tot_len, 0) == p->tot_len);
    assert(tail < sizeof(pending) / sizeof(*pending));
    pending[tail].to = node == nodes ? nodes + 1 : nodes;
    uint8_t *frame = pending[tail].frame;
    pending[tail].length = ibss_encapsulate(&node->radio, eth, p->tot_len, frame);
    assert(pending[tail].length);
    tx_sequence(frame, &node->sequence, 0);
    arp += eth[12] == 8 && eth[13] == 6;
    ++tail;
    return ERR_OK;
}

static err_t setup(struct netif *iface)
{
    node_t *node = iface->state;
    iface->name[0] = 'i';
    iface->name[1] = 'b';
    iface->mtu = 1500;
    iface->hwaddr_len = 6;
    memcpy(iface->hwaddr, node->radio.mac, 6);
    iface->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    iface->output = etharp_output;
    iface->linkoutput = output;
    return ERR_OK;
}

static void exchange(void)
{
    while (head != tail) {
        node_t *to = pending[head].to;
        sta_ethernet_t eth = ibss_receive(&to->radio, pending[head].frame,
                                          pending[head].length, ++now);
        ++head;
        assert(eth.bytes);
        struct pbuf *p = pbuf_alloc(PBUF_RAW, eth.len, PBUF_RAM);
        assert(p && pbuf_take(p, eth.bytes, eth.len) == ERR_OK);
        free(eth.bytes);
        assert(to->iface.input(p, &to->iface) == ERR_OK);
    }
    head = tail = 0;
}

static u8_t reply(void *ctx, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
    (void)pcb;
    node_t *src = ctx;
    node_t *peer = src == nodes ? nodes + 1 : nodes;
    assert(ip_addr_cmp(addr, &peer->iface.ip_addr));
    assert(p->tot_len == 28 && pbuf_get_at(p, 20) == ICMP_ER && pbuf_get_at(p, 27) == 1);
    ++src->replies;
    pbuf_free(p);
    return 1;
}

static void ping(node_t *src, node_t *dest)
{
    struct raw_pcb *pcb = raw_new(IP_PROTO_ICMP);
    assert(pcb && raw_bind(pcb, &src->iface.ip_addr) == ERR_OK);
    raw_bind_netif(pcb, &src->iface);
    raw_recv(pcb, reply, src);
    struct pbuf *p = pbuf_alloc(PBUF_IP, 8, PBUF_RAM);
    struct icmp_echo_hdr echo = {.type = ICMP_ECHO, .seqno = lwip_htons(1)};
    echo.chksum = inet_chksum(&echo, sizeof(echo));
    assert(p && pbuf_take(p, &echo, sizeof(echo)) == ERR_OK);
    assert(raw_sendto_if_src(pcb, p, &dest->iface.ip_addr, &src->iface,
                             &src->iface.ip_addr) == ERR_OK);
    pbuf_free(p);
    assert(tail && !src->replies);
    exchange();
    assert(src->replies == 1);
    raw_remove(pcb);
}

static void network(unsigned creator)
{
    memset(nodes, 0, sizeof(nodes));
    uint8_t f[STA_MAX_TX];
    size_t len = create(&nodes[creator].radio, creator ? b : a, f);
    listen(&nodes[!creator].radio, creator ? a : b);
    now = base + 300;
    observe(&nodes[!creator].radio, f, len, now);
    ip4_addr_t mask;
    IP4_ADDR(&mask, 255, 255, 255, 0);
    for (unsigned i = 0; i < 2; ++i) {
        ip4_addr_t ip;
        IP4_ADDR(&ip, 192, 0, 2, i + 1);
        struct netif *n = &nodes[i].iface;
        assert(netif_add(n, &ip, &mask, NULL, nodes + i, setup, ethernet_input));
        netif_set_link_up(n);
        netif_set_up(n);
    }
    // Start with empty neighbor caches and no gratuitous ARP traffic.
    head = tail = arp = 0;
    ping(nodes, nodes + 1);
    assert(arp >= 2);
    ping(nodes + 1, nodes);
    for (unsigned i = 0; i < 2; ++i) {
        assert(nodes[i].radio.status.data_rx >= 3 && nodes[i].radio.status.peers == 1);
        netif_remove(&nodes[i].iface);
    }
    printf("PASS  IBSS creator %c, two lwIP peers complete ARP and bidirectional ICMP\n",
           'A' + creator);
}

int main(void)
{
    admission();
    timing();
    probes();
    radio();
    data();
    lwip_init();
    network(0);
    network(1);
}
