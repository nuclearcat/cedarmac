// SPDX-License-Identifier: MIT
#include "now_frame.h"
#include <string.h>

const uint8_t now_oui[3] = {0x18, 0xfe, 0x34};
const uint8_t now_broadcast[6] = {255, 255, 255, 255, 255, 255};

enum {
    ACTION_FRAME = 0xd0, CATEGORY = 127, VENDOR = 221, ESPNOW = 4,
    MORE = 0x10, MAX_CHUNK = ESP_NOW_MAX_IE_DATA_LEN,
};

bool now_header(const uint8_t *f, size_t len)
{
    // No DS address, fragments or HT Control. The caller checks the
    // receiver and selects the correct local interface before delivery.
    return f && len >= NOW_HEADER && f[0] == ACTION_FRAME && !(f[1] & 0x87) &&
           !(f[22] & 15) && !(f[10] & 1) && memcmp(f + 10, (uint8_t[6]){0}, 6) &&
           !memcmp(f + 16, now_broadcast, 6);
}

size_t now_encode(uint8_t *out, size_t capacity, const uint8_t source[6],
                  const uint8_t dest[6], const uint8_t oui[3], uint32_t random,
                  const uint8_t *data, size_t length)
{
    if (!out || !source || !dest || !oui || !data || !length || length > ESP_NOW_MAX_DATA_LEN_V2) {
        return 0;
    }
    size_t elements = (length + MAX_CHUNK - 1) / MAX_CHUNK;
    size_t total = NOW_HEADER + NOW_ACTION + elements * NOW_IE + length;
    if (capacity < total) {
        return 0;
    }
    memset(out, 0, NOW_HEADER);
    out[0] = ACTION_FRAME;
    memcpy(out + 4, dest, 6);
    memcpy(out + 10, source, 6);
    memcpy(out + 16, now_broadcast, 6);
    uint8_t *p = out + NOW_HEADER;
    p[0] = CATEGORY;
    memcpy(p + 1, now_oui, 3);
    for (unsigned i = 0; i < 4; ++i) {
        p[4 + i] = random >> (8 * i);
    }
    p += NOW_ACTION;
    while (length) {
        size_t part = length > MAX_CHUNK ? MAX_CHUNK : length;
        p[0] = VENDOR;
        p[1] = 5 + part;
        memcpy(p + 2, oui, 3);
        p[5] = ESPNOW;
        p[6] = 2 | (length > part ? MORE : 0);
        memcpy(p + NOW_IE, data, part);
        p += NOW_IE + part;
        data += part;
        length -= part;
    }
    return total;
}

bool now_decode(const uint8_t *body, size_t length, const uint8_t oui[3], now_message_t *msg)
{
    if (!body || !msg || !oui || length < NOW_ACTION + NOW_IE || length > NOW_BODY ||
        body[0] != CATEGORY || memcmp(body + 1, now_oui, 3)) {
        return false;
    }
    uint32_t random = body[4] | (body[5] << 8) | (body[6] << 16) | ((uint32_t)body[7] << 24);
    const uint8_t *p = body + NOW_ACTION;
    size_t left = length - NOW_ACTION, copied = 0;
    uint8_t version = p[6] & 15;
    if (version != 1 && version != 2) {
        return false;
    }
    for (unsigned i = 0; left; ++i) {
        if (i >= NOW_ELEMENTS || left < NOW_IE || p[0] != VENDOR ||
            p[1] <= 5 || memcmp(p + 2, oui, 3) || p[5] != ESPNOW) {
            return false;
        }
        size_t part = p[1] - 5;
        if (part > left - NOW_IE || part > ESP_NOW_MAX_DATA_LEN_V2 - copied) {
            return false;
        }
        left -= NOW_IE + part;
        // v1 has a single element. v2 must explicitly mark every
        // continuation, including the penultimate full-size element.
        if ((version == 1 && left) || p[6] != (version | (left ? MORE : 0))) {
            return false;
        }
        memmove(msg->data + copied, p + NOW_IE, part);
        copied += part;
        p += NOW_IE + part;
    }
    msg->random = random;
    msg->version = version;
    msg->len = copied;
    return true;
}
