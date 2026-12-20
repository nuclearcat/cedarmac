// SPDX-License-Identifier: MIT
// Shared SmartConfig receive path and ESPTouch v1.
#include "esptouch.h"
#include <string.h>

uint8_t esptouch_crc(const uint8_t *data, unsigned n)
{
    uint8_t crc = 0;
    while (n--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0x8c : 0);
        }
    }
    return crc;
}

static bool v1_complete(esptouch_t *s, const uint8_t *ap)
{
    const touch_v1_t *v = &s->v1;
    const uint8_t *p = v->data;
    unsigned total = p[0], password = p[1];
    if (total > sizeof(v->data) || password > 64 || total <= 9 + password ||
        total - 9 - password > 32) {
        return false;
    }
    uint8_t check = 0;
    for (unsigned i = 0; i < total; ++i) {
        if (!(v->present[i / 8] & (1u << (i % 8)))) {
            return false;
        }
        check ^= p[i];
    }
    unsigned len = total - 9 - password;
    const uint8_t *ssid = p + 9 + password;
    if (check || esptouch_crc(ssid, len) != p[2] || esptouch_crc(ap, 6) != p[3] ||
        memchr(p + 9, 0, total - 9)) {
        return false;
    }
    smartconfig_event_got_ssid_pswd_t *out = &s->event;
    out->type = SC_TYPE_ESPTOUCH;
    out->token = total;
    memcpy(out->cellphone_ip, p + 5, 4);
    memcpy(out->password, p + 9, password);
    memcpy(out->ssid, ssid, len);
    return true;
}

// A byte arrives as two checksummed nibbles surrounding its index.
// An intact repeat can replace a missing or damaged triple in any order.
static touch_result_t v1_data(esptouch_t *s, unsigned length, const uint8_t *ap)
{
    touch_v1_t *v = &s->v1;
    unsigned symbol = length - 40;
    if (symbol >= 256) {
        if (v->step == 1 && symbol - 256 < sizeof(v->data)) {
            v->index = symbol - 256;
            v->step = 2;
        } else {
            v->step = 0;
        }
        return TOUCH_IGNORE;
    }
    if (v->step == 2) {
        uint8_t pair[] = {(uint8_t)((v->high << 4) | (symbol & 15)), v->index};
        if (esptouch_crc(pair, 2) == ((v->high & 0xf0) | (symbol >> 4))) {
            v->step = 0;
            v->data[v->index] = pair[0];
            v->present[v->index / 8] |= 1u << (v->index % 8);
            return v1_complete(s, ap) ? TOUCH_COMPLETE : TOUCH_PROGRESS;
        }
    }
    v->high = symbol;
    v->step = 1;
    return TOUCH_IGNORE;
}

static unsigned first_size(smartconfig_type_t type)
{
#ifdef CONFIG_CEDARMAC_AIRKISS
    if (type == SC_TYPE_AIRKISS) {
        return 1;
    }
#endif
    return type == SC_TYPE_ESPTOUCH_V2 ? 1048 : 515;
}

static touch_result_t guide(touch_guide_t *g, unsigned wire, smartconfig_type_t type)
{
#ifdef CONFIG_CEDARMAC_AIRKISS
    if (type == SC_TYPE_AIRKISS) {
        return airkiss_guide(g, wire);
    }
#endif
    bool v2 = type == SC_TYPE_ESPTOUCH_V2;
    // Measure overhead on the chosen path. V1 uses four descending sizes,
    // v2 repeats a sync and a length describing the number of blocks.
    if (g->matched) {
        if (v2 && g->matched == 1) {
            unsigned blocks = wire - g->first - (1071 - 1048);
            if (blocks >= 2 && blocks <= 1 + TOUCH_V2_BLOCKS) {
                g->blocks = blocks;
                g->matched = 2;
                return TOUCH_IGNORE;
            }
        } else {
            unsigned next = v2 ? g->first + (g->matched == 3 ? 23 + g->blocks : 0) :
                                 g->first - g->matched;
            if (wire == next) {
                return ++g->matched == 4 ? TOUCH_LOCK : TOUCH_IGNORE;
            }
        }
    }
    unsigned base = first_size(type);
    g->first = wire;
    g->matched = wire >= base + TOUCH_MIN_OVERHEAD && wire <= base + TOUCH_MAX_OVERHEAD;
    return v2 && g->matched ? TOUCH_HINT : TOUCH_IGNORE;
}

touch_result_t esptouch_rx(esptouch_t *s, const uint8_t *f, unsigned wire)
{
    unsigned ds = f[1] & 3;
    if ((f[0] != 0x08 && f[0] != 0x88) || (ds != 1 && ds != 2) ||
        (f[1] & 0x84) || (f[22] & 15) || (s->direction && ds != s->direction)) {
        return TOUCH_IGNORE;
    }
    const uint8_t *group = f + (ds == 1 ? 16 : 4);
    const uint8_t *ap = f + (ds == 1 ? 4 : 10);
    const uint8_t *phone = f + (ds == 1 ? 10 : 16);
    static const uint8_t zero[6];
    bool broadcast = !memcmp(group, "\xff\xff\xff\xff\xff\xff", 6);
    if (((phone[0] | ap[0]) & 1) || !memcmp(phone, ap, 6) ||
        !memcmp(phone, zero, 6) || !memcmp(ap, zero, 6) ||
        (!broadcast && memcmp(group, "\x01\0\x5e", 3))) {
        return TOUCH_IGNORE;
    }
    touch_guide_t *g = &s->guides[ds - 1];
    smartconfig_type_t type = s->type;
#ifdef CONFIG_CEDARMAC_AIRKISS
    if (type == SC_TYPE_ESPTOUCH_AIRKISS) {
        // These ranges never overlap. Keep partial guides independent
        // until one sender completes a guide on the current channel.
        if (wire >= 1 + TOUCH_MIN_OVERHEAD && wire <= 4 + TOUCH_MAX_OVERHEAD) {
            type = SC_TYPE_AIRKISS;
        } else if (wire >= 512 + TOUCH_MIN_OVERHEAD && wire <= 515 + TOUCH_MAX_OVERHEAD) {
            type = SC_TYPE_ESPTOUCH;
        } else {
            return TOUCH_IGNORE;
        }
    }
    if (type == SC_TYPE_AIRKISS) {
        if (!broadcast) {
            return TOUCH_IGNORE;
        }
        g = &s->air_guides[ds - 1];
    }
#endif
    uint16_t sequence = f[22] | (f[23] << 8);
    if (memcmp(phone, g->phone, 6) || memcmp(ap, g->ap, 6)) {
        if (s->direction) {
            return TOUCH_IGNORE;
        }
        g->matched = 0;
        memcpy(g->phone, phone, 6);
        memcpy(g->ap, ap, 6);
    } else if ((f[1] & 8) && g->sequence == sequence) {
        return TOUCH_IGNORE;
    }
    g->sequence = sequence;
    if (!s->direction) {
        touch_result_t result = guide(g, wire, type);
        if (result != TOUCH_LOCK) {
            return result;
        }
        s->type = type;
        s->direction = ds;
        s->overhead = g->first - first_size(type);
        return TOUCH_LOCK;
    }
    unsigned length = wire - s->overhead;
    touch_result_t result;
    switch (type) {
    case SC_TYPE_ESPTOUCH:
        result = v1_data(s, length, ap);
        break;
    case SC_TYPE_ESPTOUCH_V2:
        result = esptouch_v2(s, length, g);
        break;
#ifdef CONFIG_CEDARMAC_AIRKISS
    case SC_TYPE_AIRKISS:
        result = airkiss_data(s, length);
        break;
#endif
    default:
        return TOUCH_IGNORE;
    }
    if (result == TOUCH_COMPLETE) {
        s->event.bssid_set = true;
        memcpy(s->event.bssid, ap, 6);
    }
    return result;
}
