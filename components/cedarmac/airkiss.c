// SPDX-License-Identifier: MIT
// AirKiss support for an active ESP-IDF SmartConfig enrollment.
#include "esptouch.h"
#include <string.h>

touch_result_t airkiss_guide(touch_guide_t *g, unsigned wire)
{
    // Two matching rounds distinguish the short guide from an isolated
    // run of increasing sizes. Request extra dwell after the first round.
    if (!g->matched || wire != g->first + (g->matched % 4u)) {
        g->first = wire;
        g->matched = wire >= 1 + TOUCH_MIN_OVERHEAD && wire <= 1 + TOUCH_MAX_OVERHEAD;
        return TOUCH_IGNORE;
    }
    ++g->matched;
    return g->matched == 8 ? TOUCH_LOCK : g->matched == 4 ? TOUCH_HINT : TOUCH_IGNORE;
}

static bool layout(airkiss_t *a, uint8_t password, uint8_t check)
{
    return password <= 64 && a->total > password + 1 &&
           a->total - password - 1 <= 32 && esptouch_crc(&password, 1) == check;
}

// The two four-part control fields describe total length and SSID CRC,
// then password length and its CRC. Only complete fields change the layout.
static touch_result_t control(airkiss_t *a, unsigned length)
{
    unsigned part = length >> 4;
    if (part == 0 || part == 4) {
        a->next = part;
        a->ready = false;
    }
    if (part != a->next) {
        a->next = 0;
        return TOUCH_IGNORE;
    }
    a->field[part % 4] = length & 15;
    ++a->next;
    if (part != 3 && part != 7) {
        return TOUCH_IGNORE;
    }
    a->next = 0;
    uint8_t n = (a->field[0] << 4) | a->field[1];
    uint8_t check = (a->field[2] << 4) | a->field[3];
    if (part == 3) {
        // Short messages use the high bit to avoid a zero-length datagram.
        if ((n & 0xf0) == 0x80) {
            n &= 15;
        }
        if (n < 2 || n > sizeof(a->data)) {
            a->total = 0;
            a->present = 0;
            return TOUCH_IGNORE;
        }
        if (n != a->total || check != a->ssid_crc) {
            a->present = 0;
        }
        a->total = n;
        a->ssid_crc = check;
    } else {
        if (!layout(a, n, check)) {
            return TOUCH_IGNORE;
        }
        if (n != a->password) {
            a->present = 0;
        }
        a->password = n;
        a->ready = true;
    }
    return TOUCH_PROGRESS;
}

static touch_result_t finish(esptouch_t *s)
{
    airkiss_t *a = &s->airkiss;
    unsigned len = a->total - a->password - 1;
    const uint8_t *name = a->data + a->password + 1;
    if (esptouch_crc(name, len) != a->ssid_crc || memchr(name, 0, len) ||
        memchr(a->data, 0, a->password)) {
        a->present = 0;
        return TOUCH_IGNORE;
    }
    s->event.type = SC_TYPE_AIRKISS;
    s->event.token = a->data[a->password];
    memcpy(s->event.ssid, name, len);
    memcpy(s->event.password, a->data, a->password);
    return TOUCH_COMPLETE;
}

touch_result_t airkiss_data(esptouch_t *s, unsigned length)
{
    airkiss_t *a = &s->airkiss;
    if (length < 128) {
        a->pending = 0;
        return control(a, length);
    }
    a->next = 0;
    if (!a->ready || length >= 512) {
        a->pending = 0;
        return TOUCH_IGNORE;
    }
    // Two markers precede up to four bytes. Keep the last pair when
    // a retry duplicates a marker or all the previous data was lost.
    if (length < 256) {
        if (a->pending == 1 || a->pending == 2) {
            if (a->pending == 2) {
                a->check = a->block[0];
            }
            a->block[0] = length & 127;
            a->pending = 2;
        } else {
            a->check = length & 127;
            a->pending = 1;
        }
        return TOUCH_IGNORE;
    }
    unsigned index = a->block[0], offset = 4 * index;
    if (a->pending < 2 || offset >= a->total) {
        a->pending = 0;
        return TOUCH_IGNORE;
    }
    unsigned count = a->total - offset;
    if (count > 4) {
        count = 4;
    }
    a->block[a->pending - 1] = length - 256;
    if (++a->pending < 2 + count) {
        return TOUCH_IGNORE;
    }
    a->pending = 0;
    if ((esptouch_crc(a->block, count + 1) & 127) != a->check) {
        return TOUCH_IGNORE;
    }
    const uint8_t *data = a->block + 1;
    uint32_t bit = 1u << index;
    if ((a->present & bit) && memcmp(a->data + offset, data, count)) {
        a->present = 0; // A new message with the same layout.
    }
    memcpy(a->data + offset, data, count);
    a->present |= bit;
    unsigned blocks = (a->total + 3) / 4;
    return a->present == (1u << blocks) - 1 ? finish(s) : TOUCH_PROGRESS;
}
