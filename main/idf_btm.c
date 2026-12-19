// SPDX-License-Identifier: MIT
#include "idf_btm.h"
#include "dot11.h"

// Parse numeric fields without accepting truncated or wrapped values.
static int digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

static bool octet(const char **pos, uint8_t *out)
{
    const char *p = *pos;
    int high = digit(*p);
    if (high < 0 || digit(p[1]) < 0) {
        return false;
    }
    *out = (high << 4) | digit(p[1]);
    *pos += 2;
    return true;
}

static bool number(const char **pos, uint32_t limit, uint32_t *out)
{
    const char *p = *pos;
    if (*p++ != ',') {
        return false;
    }
    unsigned base = 10;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }
    uint32_t value = 0;
    const char *start = p;
    for (int d; (d = digit(*p)) >= 0; ++p) {
        if ((unsigned)d >= base || value > (limit - d) / base) {
            return false;
        }
        value = base * value + d;
    }
    *pos = p;
    *out = value;
    return p > start;
}

bool idf_btm_parse(neighbor_list_t *out, const char *input)
{
    const char *p = input;
    out->count = 0;
    if (!p || !*p) {
        return true;
    }
    if (strnlen(p, 1025) > 1024) {
        return false;
    }
    while (*p) {
        while (*p == ' ') {
            ++p;
        }
        if (!*p) {
            break;
        }
        if (out->count == CEDARMAC_MAX_NEIGHBORS || strncmp(p, "neighbor=", 9)) {
            return false;
        }
        p += 9;
        cedarmac_neighbor_t n = {0};
        for (unsigned i = 0; i < 6; ++i) {
            if ((i && *p++ != ':') || !octet(&p, &n.bssid[i])) {
                return false;
            }
        }
        uint32_t op, channel, phy;
        if (!number(&p, UINT32_MAX, &n.bssid_info) || !number(&p, 255, &op) ||
            !number(&p, 255, &channel) || !number(&p, 255, &phy)) {
            return false;
        }
        n.operating_class = op;
        n.channel = channel;
        n.phy_type = phy;
        if (*p == ',') {
            ++p;
            // Candidate Preference is the supported optional subelement.
            if (strncmp(p, "0301", 4)) {
                return false;
            }
            p += 4;
            if (!octet(&p, &n.preference)) {
                return false;
            }
            n.has_preference = true;
        }
        if (*p && *p != ' ') {
            return false;
        }
        out->entries[out->count++] = n;
    }
    return neighbors_set(out, out->entries, out->count, (uint8_t[6]){0});
}

void idf_btm_append(neighbor_list_t *list, const idf_scan_t *scan, const wifi_ap_record_t *home)
{
    for (unsigned i = 0; i < scan->count && list->count < CEDARMAC_MAX_NEIGHBORS; ++i) {
        const wifi_ap_record_t *r = &scan->list[i];
        if (!r->primary || r->primary > STA_MAX_CHANNEL || same(r->bssid, home->bssid) ||
            !home->ssid[0] || memcmp(r->ssid, home->ssid, sizeof(home->ssid)) ||
            r->authmode != home->authmode) {
            continue;
        }
        bool duplicate = false;
        for (unsigned j = 0; j < list->count; ++j) {
            duplicate |= same(r->bssid, list->entries[j].bssid);
        }
        if (!duplicate) {
            cedarmac_neighbor_t *n = &list->entries[list->count];
            *n = (cedarmac_neighbor_t){
                .operating_class = 81, .channel = r->primary,
                .phy_type = r->phy_11n ? 7 : r->phy_11g ? 6 : 5,
                .has_preference = true, .preference = 255 - list->count,
            };
            memcpy(n->bssid, r->bssid, 6);
            ++list->count;
        }
    }
}
