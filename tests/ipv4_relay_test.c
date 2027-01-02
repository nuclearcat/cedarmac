// SPDX-License-Identifier: MIT
// Exercise the same DHCP, ARP and forwarding decisions as the two Wi-Fi callbacks.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "relay.h"

#define GW 0xc0000201u
#define MGMT 0xc0000202u
#define CLIENT 0xc0000203u
#define HOST 0xc0000204u
#define BCAST 0xc00002ffu
#define REMOTE 0xc6336407u

static const relay_link_t link = {
    .station = {2, 1, 0, 0, 0, 1},
    .ap = {2, 1, 0, 0, 0, 2},
    .client = {2, 1, 0, 0, 0, 3},
    .local = MGMT,
    .gateway = GW,
    .mask = 0xffffff00,
    .discovery_port = 50123,
};
static const uint8_t router[] = {2, 1, 0, 0, 0, 4};
static const uint8_t group[] = {255, 255, 255, 255, 255, 255};
static uint8_t frame[400];
static uint8_t *const ip = frame + 14, *const udp = frame + 34, *const boot = frame + 42;

static void put16(uint8_t *p, unsigned n)
{
    p[0] = n >> 8;
    p[1] = n;
}
static void put32(uint8_t *p, uint32_t n)
{
    put16(p, n >> 16);
    put16(p + 2, n);
}

static unsigned checksum(const uint8_t *p, size_t n, unsigned sum)
{
    for (size_t i = 0; i < n; ++i) {
        sum += i % 2 ? p[i] : p[i] << 8;
    }
    while (sum > 65535) {
        sum = (sum & 65535) + (sum >> 16);
    }
    return 65535 - sum;
}

static unsigned udp_check(unsigned n)
{
    return checksum(udp, n, 65535 - checksum(ip + 12, 8, 17 + n));
}

static void ethernet(bool client, bool broadcast, unsigned type)
{
    memset(frame, 0, sizeof(frame));
    memcpy(frame, broadcast ? group : client ? link.ap : link.station, 6);
    memcpy(frame + 6, client ? link.client : router, 6);
    put16(frame + 12, type);
}

static size_t datagram(uint32_t src, uint32_t dst, unsigned from, unsigned to, unsigned payload)
{
    size_t n = payload + 8;
    ip[0] = 0x45;
    ip[8] = 63;
    ip[9] = 17;
    put16(ip + 2, n + 20);
    put32(ip + 12, src);
    put32(ip + 16, dst);
    put16(ip + 10, checksum(ip, 20, 0));
    put16(udp, from);
    put16(udp + 2, to);
    put16(udp + 4, n);
    put16(udp + 6, udp_check(n));
    return 34 + n;
}

// Make the UDP checksum cover an odd number of bytes too.
static size_t dhcp(unsigned type, uint32_t address, bool renewal)
{
    bool out = type == 1 || type == 3 || type == 4 || type == 7;
    ethernet(out, !renewal, 0x0800);
    boot[0] = out ? 1 : 2;
    boot[1] = 1;
    boot[2] = 6;
    boot[4] = 50;
    memcpy(boot + 28, link.client, 6);
    put32(boot + 236, 0x63825363);
    uint8_t *p = boot + 240;
    *p++ = 53;
    *p++ = 1;
    *p++ = type;
    *p++ = 54;
    *p++ = 4;
    put32(p, GW);
    p += 4;
    if (out) {
        if (renewal) {
            put32(boot + 12, address);
        } else if (type != 1) {
            *p++ = 50;
            *p++ = 4;
            put32(p, address);
            p += 4;
        }
    } else if (type != 6) {
        put32(boot + 16, address);
        *p++ = 51;
        *p++ = 4;
        put32(p, 30);
        p += 4;
    }
    *p++ = 0;
    *p++ = 255;
    return datagram(out ? (renewal ? address : 0) : GW, renewal ? (out ? GW : address) : UINT32_MAX,
                    out ? 68 : 67, out ? 67 : 68, p - boot);
}

static relay_action_t pass(relay_lease_t *s, bool client, size_t bytes, int64_t now)
{
    return relay_frame(&link, s, client, frame, bytes, now);
}

static relay_lease_t acquire(void)
{
    relay_lease_t s = {0};
    size_t n = dhcp(1, 0, false);
    assert(pass(&s, true, n, 100) == RELAY_TO_LAN);
    assert(boot[10] == 0x80 && udp_check(n - 34) == 0 && !memcmp(frame + 6, link.station, 6));
    assert(!memcmp(boot + 28, link.client, 6));
    assert(pass(&s, false, dhcp(2, CLIENT, false), 110) == RELAY_TO_AP);
    assert(!s.address && !memcmp(frame, link.client, 6) && !memcmp(frame + 6, link.ap, 6));
    assert(pass(&s, true, dhcp(3, CLIENT, false), 120) == RELAY_TO_LAN);
    assert(pass(&s, false, dhcp(5, CLIENT, false), 130) == RELAY_TO_AP);
    assert(s.address == CLIENT && !s.confirmed && s.expires == 30120);
    return s;
}

static void leases(void)
{
    relay_lease_t s = {0};
    assert(pass(&s, false, dhcp(5, CLIENT, false), 10) == RELAY_DROP);
    uint32_t invalid[] = {0, GW, MGMT, BCAST, BCAST & link.mask, REMOTE};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        assert(pass(&s, true, dhcp(3, invalid[i], false), 12) == RELAY_DROP);
    }
    size_t n = dhcp(3, CLIENT, false);
    for (size_t i = 0; i < n; ++i) {
        assert(pass(&s, true, i, 40) == RELAY_DROP);
    }
    assert(!s.pending);
    udp[6] = udp[7] = 0; // IPv4 allows an absent UDP checksum.
    assert(pass(&s, true, n, 50) == RELAY_TO_LAN && !udp[6] && !udp[7]);
    n = dhcp(5, CLIENT, false);
    for (size_t i = 0; i < n; ++i) {
        assert(pass(&s, false, i, 61) != RELAY_TO_AP);
    }
    assert(!s.address);
    assert(pass(&s, false, dhcp(5, HOST, false), 65) == RELAY_DROP);
    for (size_t i = 0; i < 6; i++) {
        n = dhcp(5, CLIENT, false);
        if (i == 0) {
            boot[4]++; // wrong transaction
        }
        if (i == 1) {
            boot[248]++; // wrong server identifier
        }
        if (i == 2) {
            boot[250] = 5; // invalid lease length
        }
        if (i == 3) {
            put32(boot + 251, 0); // missing lifetime
        }
        if (i == 4) {
            boot[28]++; // unrelated client
        }
        if (i == 5) {
            boot[4]++; // invalid checksum
        }
        if (i != 5) {
            udp[6] = udp[7] = 0;
        }
        assert(pass(&s, false, n, 70) != RELAY_TO_AP && !s.address);
    }
    assert(pass(&s, false, dhcp(5, CLIENT, false), 31001) == RELAY_DROP);
    s = acquire();
    assert(!relay_bound(&s, s.expires));
    s.confirmed = true;
    assert(pass(&s, true, dhcp(3, CLIENT, true), 15000) == RELAY_TO_IP);
    assert(!(boot[10] & 0x80));
    assert(pass(&s, false, dhcp(5, CLIENT, true), 15020) == RELAY_TO_AP);
    assert(s.confirmed && s.expires == 45000 && relay_bound(&s, 44999));
    assert(pass(&s, false, dhcp(5, CLIENT, true), 16000) == RELAY_DROP);
    assert(pass(&s, true, dhcp(7, CLIENT, true), 17000) == RELAY_TO_IP && !s.address);
    s = acquire();
    assert(pass(&s, true, dhcp(4, CLIENT, false), 140) == RELAY_TO_LAN && !s.address);
    s = acquire();
    assert(pass(&s, true, dhcp(3, CLIENT, true), 1000) == RELAY_TO_IP);
    assert(pass(&s, false, dhcp(6, 0, false), 1020) == RELAY_TO_AP && !s.address);
}

static size_t arp(bool client, unsigned op, uint32_t sender, uint32_t target)
{
    ethernet(client, op == 1, 0x0806);
    uint8_t *a = frame + 14;
    memcpy(a, (uint8_t[]){0, 1, 8, 0, 6, 4, 0, 0}, 8);
    a[7] = op;
    memcpy(a + 8, frame + 6, 6);
    put32(a + 14, sender);
    if (op == 2) {
        memcpy(a + 18, frame, 6);
    }
    put32(a + 24, target);
    return 42;
}

static void proxy(void)
{
    relay_lease_t s = acquire();
    assert(pass(&s, false, arp(false, 1, HOST, CLIENT), 135) == RELAY_LOCAL);
    assert(pass(&s, true, arp(true, 1, 0, CLIENT), 140) == RELAY_TO_LAN && !s.confirmed);
    assert(pass(&s, false, arp(false, 2, CLIENT, 0), 142) == RELAY_TO_AP && !s.confirmed);
    assert(pass(&s, true, arp(true, 1, CLIENT, GW), 144) == RELAY_TO_LAN && s.confirmed);
    assert(!memcmp(frame + 6, link.station, 6) && !memcmp(frame + 22, link.station, 6));
    assert(pass(&s, false, arp(false, 2, GW, CLIENT), 150) == RELAY_TO_AP);
    assert(!memcmp(frame, link.client, 6) && !memcmp(frame + 32, link.client, 6));
    assert(!memcmp(frame + 6, link.ap, 6) && !memcmp(frame + 22, link.ap, 6));
    assert(pass(&s, false, arp(false, 1, HOST, CLIENT), 160) == RELAY_PROXY);
    assert(frame[21] == 2 && !memcmp(frame, router, 6) && !memcmp(frame + 32, router, 6));
    assert(!memcmp(frame + 6, link.station, 6) && !memcmp(frame + 22, link.station, 6));
    assert(!memcmp(frame + 28, (uint8_t[]){192, 0, 2, 3}, 4));
    assert(!memcmp(frame + 38, (uint8_t[]){192, 0, 2, 4}, 4));
    assert(pass(&s, false, arp(false, 1, HOST, MGMT), 170) == RELAY_LOCAL);
    assert(pass(&s, false, arp(false, 1, HOST, GW), 170) == RELAY_LOCAL);
    assert(pass(&s, false, arp(false, 1, 0, CLIENT), 170) == RELAY_LOCAL);
    assert(pass(&s, false, arp(false, 1, REMOTE, CLIENT), 170) == RELAY_LOCAL);
    assert(pass(&s, false, arp(false, 1, HOST, CLIENT), 30120) == RELAY_LOCAL);
    assert(pass(&s, true, arp(true, 1, HOST, GW), 180) == RELAY_DROP);
    assert(pass(&s, true, arp(true, 1, 0, GW), 180) == RELAY_DROP);
    assert(pass(&s, true, arp(true, 2, CLIENT, GW), 180) == RELAY_DROP);
    size_t n = arp(false, 1, HOST, CLIENT);
    frame[22] ^= 2;
    assert(pass(&s, false, n, 190) == RELAY_LOCAL);
}

static size_t message(bool client, uint32_t src, uint32_t dst, unsigned port)
{
    ethernet(client, dst == BCAST || dst == UINT32_MAX, 0x0800);
    return datagram(src, dst, 50122, port, 12);
}

static void data(void)
{
    relay_lease_t s = acquire();
    assert(pass(&s, true, message(true, HOST, REMOTE, 443), 220) == RELAY_DROP && !s.confirmed);
    assert(pass(&s, true, message(true, CLIENT, REMOTE, 443), 230) == RELAY_TO_IP && s.confirmed);
    assert(pass(&s, true, message(true, CLIENT, GW, 53), 240) == RELAY_TO_IP);
    assert(pass(&s, false, message(false, HOST, MGMT, 123), 245) == RELAY_LOCAL);
    size_t n = message(false, REMOTE, CLIENT, 123);
    uint8_t original[400];
    memcpy(original, frame, n);
    assert(pass(&s, false, n, 250) == RELAY_TO_AP);
    assert(!memcmp(frame + 12, original + 12, n - 12) && !memcmp(frame, link.client, 6));
    n = message(true, CLIENT, REMOTE, 5555);
    frame[6] ^= 2;
    assert(pass(&s, true, n, 260) == RELAY_DROP);
    n = message(true, CLIENT, REMOTE, 5555);
    ip[10] ^= 2;
    assert(pass(&s, true, n, 265) == RELAY_DROP);
    n = message(true, CLIENT, REMOTE, 5555);
    ip[6] = 0x20;
    put16(ip + 10, 0);
    put16(ip + 10, checksum(ip, 20, 0));
    assert(pass(&s, true, n, 265) == RELAY_DROP);
    assert(pass(&s, true, message(true, CLIENT, BCAST, 50123), 270) == RELAY_DISCOVERY_TO_LAN);
    assert(pass(&s, false, message(false, HOST, UINT32_MAX, 50123), 280) == RELAY_BROADCAST);
    assert(pass(&s, false, message(false, HOST, BCAST, 50124), 285) == RELAY_LOCAL);
    assert(pass(&s, true, message(true, CLIENT, BCAST, 50124), 290) == RELAY_DROP);
    assert(pass(&s, false, message(false, CLIENT, BCAST, 50123), 300) == RELAY_LOCAL);
    relay_link_t closed = link;
    closed.discovery_port = 0;
    n = message(false, HOST, BCAST, 50123);
    assert(relay_frame(&closed, &s, false, frame, n, 301) == RELAY_LOCAL);
    memset(closed.client, 0, 6);
    n = message(false, HOST, CLIENT, 80);
    assert(relay_frame(&closed, &s, false, frame, n, 302) == RELAY_LOCAL);
    assert(pass(&s, false, n, 31000) == RELAY_LOCAL);
    ethernet(true, false, 0x888e);
    assert(pass(&s, true, 64, 310) == RELAY_DROP);
}

int main(void)
{
    leases();
    proxy();
    data();
    puts("PASS  IPv4 relay DHCP, proxy ARP, unicast and discovery");
}
