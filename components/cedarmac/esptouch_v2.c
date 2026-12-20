// SPDX-License-Identifier: MIT
// ESPTouch v2 enrollment. Each block spans eight indexed bit planes.
// Text uses the last plane for a short checksum. Binary blocks reserve
// their sixth byte for the full checksum.
#include "esptouch.h"
#include "esptouch_key.h"
#include <string.h>

static unsigned field(touch_field_t *f, unsigned offset, unsigned len, bool binary)
{
    unsigned width = binary ? 5 : 6;
    unsigned count = (len + width - 1) / width;
    *f = (touch_field_t){.offset = offset, .width = width, .count = count};
    return offset + count * width;
}

static unsigned security(const uint8_t *h)
{
    return (h[4] >> 1) & 3;
}

static bool header(esptouch_t *s, const touch_guide_t *g, const uint8_t h[6])
{
    unsigned ssid = h[0] & 127, password = h[1] & 127, reserved = h[2] & 127;
    unsigned crypt = security(h);
    // Encrypted setup requires the sender's per-message IV (mode 2).
    // Never fall back to the fixed-IV format from CVE-2024-53845.
    if (!ssid || ssid > 32 || password > 64 || reserved > TOUCH_RESERVED ||
        (h[4] & 0xe1) != 1 || crypt != (s->key ? 2 : 0) ||
        h[3] != esptouch_crc(g->ap, 6)) {
        return false;
    }

    // The sender combines two text fields, separates mixed encodings,
    // or encrypts them together. The SSID always occupies its own blocks.
    touch_field_t parts[3];
    unsigned offset;
    if (crypt) {
        unsigned padded = ((password + reserved) / 16 + 1) * 16;
        offset = field(&parts[0], 0, padded, true);
        offset = field(&parts[1], offset, 20, true);
    } else if ((h[1] | h[2]) & 128) {
        offset = field(&parts[0], 0, password, h[1] & 128);
        offset = field(&parts[1], offset, reserved, h[2] & 128);
    } else {
        offset = field(&parts[0], 0, password + reserved, false);
        offset = field(&parts[1], offset, 0, false);
    }
    unsigned size = field(&parts[2], offset, ssid, h[0] & 128);
    touch_v2_t *v = &s->v2;
    if (size > sizeof(v->data) ||
        1 + parts[0].count + parts[1].count + parts[2].count != g->blocks) {
        return false;
    }
    if (memcmp(v->header, h, 6)) {
        v->present = 0;
        memcpy(v->fields, parts, sizeof(parts));
        memcpy(v->header, h, 6);
    }
    return true;
}

static bool encoding(const uint8_t *data, uint8_t descriptor)
{
    uint8_t bits = 0;
    for (unsigned i = 0; i < (descriptor & 127); ++i) {
        bits |= data[i];
    }
    return !((bits ^ descriptor) & 128);
}

static bool complete(esptouch_t *s)
{
    touch_v2_t *v = &s->v2;
    const uint8_t *h = v->header;
    unsigned ssid = h[0] & 127, password = h[1] & 127, reserved = h[2] & 127;
    unsigned crypt = security(h);
    const uint8_t *name = v->data + v->fields[2].offset;
    if (!encoding(name, h[0]) || memchr(name, 0, ssid)) {
        return false;
    }
    if (crypt) {
        static const uint8_t zero[16];
        unsigned size = ((password + reserved) / 16 + 1) * 16;
        const uint8_t *iv = v->data + v->fields[1].offset;
        if (!memcmp(iv, zero, sizeof(zero)) ||
            !esptouch_decrypt(s->key, iv, v->data, size, password + reserved)) {
            return false;
        }
    }
    unsigned off = !crypt && ((h[1] | h[2]) & 128) ? v->fields[1].offset : password;
    const uint8_t *extra = v->data + off;
    if (!encoding(v->data, h[1]) || !encoding(extra, h[2]) || memchr(v->data, 0, password)) {
        return false;
    }
    s->event.type = SC_TYPE_ESPTOUCH_V2;
    s->event.token = (h[4] >> 3) & 3;
    memcpy(s->event.ssid, name, ssid);
    memcpy(s->event.password, v->data, password);
    memcpy(v->reserved, extra, reserved);
    return true;
}

static bool block(const uint8_t symbols[8], unsigned width, uint8_t out[6])
{
    bool text = width == 6;
    for (unsigned bit = 0; bit < (text ? 7u : 8u); ++bit) {
        for (unsigned i = 0; i < 6; ++i) {
            out[i] |= ((symbols[bit] >> (5 - i)) & 1) << bit;
        }
    }
    uint8_t check = esptouch_crc(out, width);
    return text ? (check & 63) == symbols[7] : check == out[5];
}

touch_result_t esptouch_v2(esptouch_t *s, unsigned length, const touch_guide_t *g)
{
    touch_v2_t *v = &s->v2;
    if (length == 1048 || length == 1071u + g->blocks) {
        v->sequence = 0;
        v->planes = 0;
        return TOUCH_IGNORE;
    }
    if (length >= 128 && length < 128u + g->blocks - 1) {
        v->sequence = length - 128 + 1;
        v->planes = 0;
        return TOUCH_IGNORE;
    }
    if (length >= 1024 || !(length & 64) || v->sequence >= g->blocks) {
        return TOUCH_IGNORE;
    }
    unsigned plane = length >> 7;
    v->symbols[plane] = length & 63;
    v->planes |= 1u << plane;
    if (v->planes != 255) {
        return TOUCH_IGNORE;
    }
    unsigned sequence = v->sequence;
    v->sequence = 255; // Require a new marker before consuming more data.
    uint8_t bytes[6] = {0};
    if (!sequence) {
        v->valid = block(v->symbols, 5, bytes) && header(s, g, bytes);
        return v->valid ? TOUCH_PROGRESS : TOUCH_IGNORE;
    }
    if (!v->valid) {
        return TOUCH_IGNORE;
    }
    unsigned index = sequence - 1;
    for (unsigned i = 0; i < 3; ++i) {
        const touch_field_t *f = &v->fields[i];
        if (index >= f->count) {
            index -= f->count;
            continue;
        }
        if (!block(v->symbols, f->width, bytes)) {
            return TOUCH_IGNORE;
        }
        memcpy(v->data + f->offset + index * f->width, bytes, f->width);
        v->present |= UINT64_C(1) << (sequence - 1);
        break;
    }
    if (v->present != (UINT64_C(1) << (g->blocks - 1)) - 1) {
        return TOUCH_PROGRESS;
    }
    v->present = 0;
    if (complete(s)) {
        return TOUCH_COMPLETE;
    }
    memset(v->data, 0, sizeof(v->data));
    return TOUCH_IGNORE;
}
