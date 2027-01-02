// SPDX-License-Identifier: MIT
#include "relay.h"
#include <string.h>

enum { ETH = 14, IP = 20, UDP = 8, BOOTP = 240, ARP = 28 };
enum { DISCOVER = 1, OFFER, REQUEST, DECLINE, ACK, NAK, RELEASE };
static const uint8_t broadcast[6] = {255, 255, 255, 255, 255, 255};

static unsigned read16(const uint8_t *p)
{
    return (p[0] << 8) | p[1];
}

static uint32_t read32(const uint8_t *p)
{
    return ((uint32_t)read16(p) << 16) | read16(p + 2);
}

static bool same(const uint8_t *a, const uint8_t *b)
{
    return !memcmp(a, b, 6);
}

static bool individual(const uint8_t *mac)
{
    return !(mac[0] & 1) && !same(mac, (uint8_t[6]){0});
}

static bool host(const relay_link_t *l, uint32_t ip)
{
    uint32_t id = ip & ~l->mask;
    return l->mask && !((ip ^ l->local) & l->mask) && id && id != ~l->mask;
}

bool relay_bound(const relay_lease_t *s, int64_t now)
{
    return s->address && now >= 0 && now < s->expires;
}

static relay_action_t to_ap(const relay_link_t *l, uint8_t *eth)
{
    // The SoftAP is the link-layer next hop for every peer on the LAN.
    memcpy(eth, l->client, 6);
    memcpy(eth + 6, l->ap, 6);
    return RELAY_TO_AP;
}

typedef struct {
    uint8_t type;
    uint32_t requested, server, lifetime;
} options_t;

static bool options(options_t *o, const uint8_t *p, size_t n)
{
    unsigned seen = 0;
    while (n) {
        unsigned tag = *p++;
        --n;
        if (!tag) {
            continue;
        }
        if (tag == 255) {
            return o->type != 0;
        }
        if (!n) {
            return false;
        }
        unsigned len = *p++;
        --n;
        if (len > n || tag == 52) {
            return false; // No overloaded option fields.
        }
        if (tag == 50 || tag == 51 || tag == 53 || tag == 54) {
            unsigned bit = 1u << (tag - 50);
            if ((seen & bit) || len != (tag == 53 ? 1 : 4)) {
                return false;
            }
            seen |= bit;
            switch (tag) {
            case 50:
                o->requested = read32(p);
                break;
            case 51:
                o->lifetime = read32(p);
                break;
            case 53:
                o->type = *p;
                break;
            case 54:
                o->server = read32(p);
                break;
            }
        }
        n -= len;
        p += len;
    }
    return false;
}

static unsigned sum16(unsigned sum, const uint8_t *p, size_t n)
{
    while (n >= 2) {
        sum += read16(p);
        n -= 2;
        p += 2;
    }
    if (n) {
        sum += *p << 8;
    }
    while (sum >> 16) {
        sum = (sum & 65535) + (sum >> 16);
    }
    return sum;
}

static unsigned udp_sum(const uint8_t *ip, const uint8_t *udp, size_t n)
{
    return sum16(sum16(17 + n, ip + 12, 8), udp, n);
}

// The client keeps its real BOOTP chaddr and client identifier. The router
// cannot unicast the initial reply to that MAC over a three-address link.
static relay_action_t request(const relay_link_t *l, relay_lease_t *s, const options_t *o,
                              uint8_t *eth, uint8_t *udp, size_t n, int64_t now)
{
    uint8_t *ip = eth + ETH, *boot = udp + UDP;
    uint32_t src = read32(ip + 12), ci = read32(boot + 12), dst = read32(ip + 16);
    if (src != ci || (ci && (ci != s->address || !relay_bound(s, now))) ||
        (o->server && o->server != l->gateway) || (dst != UINT32_MAX && dst != l->gateway)) {
        return RELAY_DROP;
    }
    if (o->type == DECLINE || o->type == RELEASE) {
        if (!relay_bound(s, now) || (o->type == RELEASE ? ci : o->requested) != s->address) {
            return RELAY_DROP;
        }
        *s = (relay_lease_t){0};
    } else {
        if (o->type != DISCOVER && o->type != REQUEST) {
            return RELAY_DROP;
        }
        uint32_t addr = o->requested ? o->requested : ci;
        if (o->type == REQUEST &&
            (!host(l, addr) || addr == l->gateway || addr == l->local || (ci && addr != ci))) {
            return RELAY_DROP;
        }
        s->pending = o->type;
        s->xid = read32(boot + 4);
        s->requested = addr;
        s->sent = now;
    }
    if (ci && dst == l->gateway) {
        return RELAY_TO_IP;
    }
    if (!ci && !(boot[10] & 0x80)) {
        boot[10] |= 0x80;
        if (read16(udp + 6)) {
            udp[6] = udp[7] = 0;
            unsigned check = 65535 - udp_sum(ip, udp, n);
            if (!check) {
                check = 65535;
            }
            udp[6] = check >> 8;
            udp[7] = check;
        }
    }
    memcpy(eth, broadcast, 6);
    memcpy(eth + 6, l->station, 6);
    return RELAY_TO_LAN;
}

static relay_action_t dhcp(const relay_link_t *l, relay_lease_t *s, bool client, uint8_t *eth,
                           uint8_t *udp, size_t n, int64_t now)
{
    uint8_t *ip = eth + ETH, *boot = udp + UDP;
    if (n < UDP + BOOTP || !same(boot + 28, l->client)) {
        return client ? RELAY_DROP : RELAY_LOCAL;
    }
    options_t o = {0};
    if (boot[0] != (client ? 1 : 2) || boot[1] != 1 || boot[2] != 6 || read32(boot + 24) ||
        read32(boot + 236) != 0x63825363 || (read16(udp + 6) && udp_sum(ip, udp, n) != 65535) ||
        !options(&o, boot + BOOTP, n - UDP - BOOTP)) {
        return RELAY_DROP;
    }
    if (client) {
        return request(l, s, &o, eth, udp, n, now);
    }

    // This example expects the DHCP server to be the router. Never learn
    // an address from an unsolicited offer, an ARP packet or ordinary data.
    if (read32(ip + 12) != l->gateway || o.server != l->gateway || read32(boot + 4) != s->xid ||
        now < s->sent || now - s->sent > 30000) {
        return RELAY_DROP;
    }
    if (s->pending == DISCOVER && o.type == OFFER) {
        return to_ap(l, eth);
    }
    if (s->pending != REQUEST) {
        return RELAY_DROP;
    }
    if (o.type == NAK) {
        *s = (relay_lease_t){0};
    } else {
        uint32_t addr = read32(boot + 16);
        int64_t duration = (int64_t)o.lifetime * 1000;
        if (o.type != ACK || addr != s->requested || !duration || s->sent > INT64_MAX - duration ||
            now - s->sent >= duration) {
            return RELAY_DROP;
        }
        bool confirmed = s->confirmed && s->address == addr && relay_bound(s, now);
        *s =
            (relay_lease_t){.address = addr, .expires = s->sent + duration, .confirmed = confirmed};
    }
    return to_ap(l, eth);
}

static relay_action_t arp(const relay_link_t *l, relay_lease_t *s, bool client, uint8_t *eth)
{
    uint8_t *a = eth + ETH;
    unsigned op = read16(a + 6);
    if (memcmp(a, (uint8_t[]){0, 1, 8, 0, 6, 4}, 6) || (op != 1 && op != 2) ||
        !same(eth + 6, a + 8)) {
        return client ? RELAY_DROP : RELAY_LOCAL;
    }
    uint32_t sender = read32(a + 14), target = read32(a + 24);
    if (client) {
        // The client resolves LAN peers normally. Its probes and announcements
        // can cover only its own lease.
        bool probe = op == 1 && !sender && target == s->address;
        if (op != 1 || (!probe && sender != s->address) || !host(l, target) || target == l->local) {
            return RELAY_DROP;
        }
        if (!probe) {
            s->confirmed = true;
        }
        memcpy(eth, broadcast, 6);
        memcpy(eth + 6, l->station, 6);
        memcpy(a + 8, l->station, 6);
        memset(a + 18, 0, 6);
        return RELAY_TO_LAN;
    }
    // A reply to the client's address probe has a zero target IP. Let
    // the client see the conflict and decline its lease before using it.
    bool conflict = !s->confirmed && sender == s->address && !target && op == 2;
    if (!conflict && (target != s->address || !host(l, sender) ||
                      sender == target || sender == l->local)) {
        return RELAY_LOCAL;
    }
    if (op == 2 && same(a + 18, l->station)) {
        memcpy(a + 8, l->ap, 6);
        memcpy(a + 18, l->client, 6);
        return to_ap(l, eth);
    }
    if (op != 1 || !s->confirmed) {
        return RELAY_LOCAL;
    }

    // Reply only for the connected client's confirmed, unexpired lease.
    // In particular, do not answer address probes with a zero sender IP.
    memcpy(eth, a + 8, 6);
    memcpy(eth + 6, l->station, 6);
    a[7] = 2;
    memcpy(a + 18, a + 8, 10);
    memcpy(a + 8, l->station, 6);
    a[14] = target >> 24;
    a[15] = target >> 16;
    a[16] = target >> 8;
    a[17] = target;
    return RELAY_PROXY;
}

relay_action_t relay_frame(const relay_link_t *l, relay_lease_t *s, bool client, uint8_t *eth,
                           size_t n, int64_t now)
{
    relay_action_t skip = client ? RELAY_DROP : RELAY_LOCAL;
    if (n < ETH || n > 1514 || !individual(l->client) || !host(l, l->local) ||
        !host(l, l->gateway) || (client && !same(eth + 6, l->client)) ||
        (!client && (!individual(eth + 6) || same(eth + 6, l->station) ||
                     same(eth + 6, l->client) || same(eth + 6, l->ap)))) {
        return skip;
    }
    bool group = same(eth, broadcast);
    if (!group && !same(eth, client ? l->ap : l->station)) {
        return skip;
    }
    if (read16(eth + 12) == 0x0806 && n >= ETH + ARP && relay_bound(s, now)) {
        return arp(l, s, client, eth);
    }
    if (read16(eth + 12) != 0x0800 || n < ETH + IP) {
        return skip;
    }
    uint8_t *ip = eth + ETH;
    unsigned total = read16(ip + 2);
    if (ip[0] != 0x45 || total < IP || total > n - ETH || (read16(ip + 6) & 0x3fff) || !ip[8] ||
        sum16(0, ip, IP) != 65535) {
        return skip;
    }
    uint32_t src = read32(ip + 12), dst = read32(ip + 16);
    bool discovery = false;
    if (ip[9] == 17) {
        uint8_t *udp = ip + IP;
        if (total < IP + UDP || read16(udp + 4) != total - IP) {
            return skip;
        }
        unsigned from = read16(udp), to = read16(udp + 2);
        if (from == (client ? 68 : 67) && to == (client ? 67 : 68)) {
            return dhcp(l, s, client, eth, udp, total - IP, now);
        }
        if (to == 67 || to == 68 || from == 67 || from == 68) {
            return skip;
        }
        discovery = l->discovery_port && to == l->discovery_port;
    } else if (ip[9] != 1 && ip[9] != 6) {
        return skip;
    }
    if (!relay_bound(s, now) || !src || src == l->local || src >= 0xe0000000) {
        return skip;
    }
    bool bcast = dst == UINT32_MAX || dst == (l->local | ~l->mask);
    if (client) {
        if (src != s->address || dst == s->address || dst == l->local ||
            (!bcast && (!dst || group || dst >= 0xe0000000))) {
            return RELAY_DROP;
        }
        if (bcast && !discovery) {
            return RELAY_DROP;
        }
        s->confirmed = true;
        if (!bcast) {
            return RELAY_TO_IP;
        }
        memcpy(eth, broadcast, 6);
        memcpy(eth + 6, l->station, 6);
        return RELAY_DISCOVERY_TO_LAN;
    }
    if (src == s->address) {
        return RELAY_LOCAL;
    }
    if (dst == s->address && !group) {
        return to_ap(l, eth);
    }
    if (discovery && group && bcast && host(l, src)) {
        to_ap(l, eth);
        return RELAY_BROADCAST;
    }
    return RELAY_LOCAL;
}
