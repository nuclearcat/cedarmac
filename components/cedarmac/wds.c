// SPDX-License-Identifier: MIT
#include "wds.h"
#include "dot11.h"

static bool unicast(const uint8_t *mac)
{
    return !(mac[0] & 1) && !same(mac, (const uint8_t[6]){0});
}

bool wds_contains(const cedarmac_wds_config_t *cfg, const uint8_t *mac)
{
    for (unsigned i = 0; i < cfg->count; ++i) {
        if (same(mac, cfg->clients[i])) {
            return true;
        }
    }
    return false;
}

bool wds_valid(const cedarmac_wds_config_t *cfg, const uint8_t *station)
{
    if (!cfg->receive || !cfg->count || cfg->count > CEDARMAC_WDS_CLIENTS) {
        return false;
    }
    for (unsigned i = 0; i < cfg->count; ++i) {
        const uint8_t *addr = cfg->clients[i];
        if (!unicast(addr) || same(addr, station)) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (same(addr, cfg->clients[j])) {
                return false;
            }
        }
    }
    return true;
}

// Only untagged Ethernet II. Keep the controlled port and IEEE 802.1
// reserved link-local group addresses on their original segment.
bool wds_forwardable(const uint8_t *dest, unsigned type)
{
    static const uint8_t link_local[] = {1, 0x80, 0xc2, 0, 0};
    return type >= 0x0600 && type != 0x888e && type != 0x8100 && type != 0x88a8 &&
           (dest[5] > 15 || memcmp(dest, link_local, sizeof(link_local))) &&
           !same(dest, (const uint8_t[6]){0});
}

bool wds_uplink(const cedarmac_wds_config_t *cfg, const uint8_t *station, const uint8_t *ap,
                const uint8_t *frame, size_t len)
{
    return frame && len >= 14 && len <= STA_MAX_ETHERNET &&
           wds_contains(cfg, frame + 6) && !same(frame + 6, ap) &&
           !same(frame, station) && !wds_contains(cfg, frame) &&
           wds_forwardable(frame, (frame[12] << 8) | frame[13]);
}

unsigned wds_route(const cedarmac_wds_config_t *cfg, const uint8_t *station, bool four,
                   const uint8_t *dest, const uint8_t *src, unsigned protocol)
{
    if (!unicast(src) || same(src, station) || wds_contains(cfg, src)) {
        return 0; // Drop reflected traffic, including our own broadcasts.
    }
    bool group = dest[0] & 1;
    unsigned route = (group || same(dest, station)) ? WDS_LOCAL : 0;
    if ((group || (four && wds_contains(cfg, dest))) && wds_forwardable(dest, protocol)) {
        route |= WDS_WIRED;
    }
    return route;
}

#ifdef CONFIG_CEDARMAC_AP_WDS
bool wds_ap_valid(const cedarmac_ap_wds_config_t *cfg, const uint8_t *ap)
{
    if (!cfg || !cfg->count || cfg->count > CEDARMAC_WDS_CLIENTS) {
        return false;
    }
    for (unsigned i = 0; i < cfg->count; ++i) {
        const cedarmac_ap_wds_route_t *r = &cfg->routes[i];
        if (!unicast(r->station) || !unicast(r->client) ||
            same(r->station, ap) || same(r->client, ap)) {
            return false;
        }
        for (unsigned j = 0; j < cfg->count; ++j) {
            if (same(r->client, cfg->routes[j].station) ||
                (j < i && same(r->client, cfg->routes[j].client))) {
                return false;
            }
        }
    }
    return true;
}

const uint8_t *wds_ap_station(const cedarmac_ap_wds_config_t *cfg, const uint8_t *addr)
{
    for (unsigned i = 0; cfg && i < cfg->count; ++i) {
        const cedarmac_ap_wds_route_t *r = &cfg->routes[i];
        if (same(addr, r->station) || same(addr, r->client)) {
            return r->station;
        }
    }
    return NULL;
}
#endif
