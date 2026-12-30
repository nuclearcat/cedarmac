// SPDX-License-Identifier: MIT
#pragma once

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Management header followed by category, Espressif OUI, random value
// and up to six vendor elements. The radio adds the FCS and optional CCMP.
enum {
    NOW_HEADER = 24, NOW_ACTION = 8, NOW_IE = 7,
    NOW_MAX_DATA = 1470, NOW_MAX_CHUNK = 250,
    NOW_ELEMENTS = (NOW_MAX_DATA + NOW_MAX_CHUNK - 1) / NOW_MAX_CHUNK,
    NOW_BODY = NOW_ACTION + NOW_IE * NOW_ELEMENTS + NOW_MAX_DATA,
    NOW_FRAME = NOW_HEADER + NOW_BODY,
};

extern const uint8_t now_oui[3];
extern const uint8_t now_broadcast[6];

typedef struct {
    uint32_t random;
    size_t len;
    uint8_t version;
#ifdef CONFIG_CEDARMAC_NOW_ONLY
    uint8_t data[NOW_MAX_DATA];
#else
    // Share scratch space between CCMP (whole AES blocks) and IE reassembly.
    _Alignas(4) uint8_t data[(NOW_BODY + 15) & ~15];
#endif
} now_message_t;

// Buffer lengths exclude the FCS. Sequence numbers and retries are owned
// by the transmit queue. Applications cannot specify a raw frame.
size_t now_encode(uint8_t *out, size_t capacity, const uint8_t source[6],
                  const uint8_t dest[6], const uint8_t oui[3], uint32_t random,
                  const uint8_t *data, size_t length);
bool now_header(const uint8_t *frame, size_t len);
// The authenticated body may be in message->data for in-place reassembly.
bool now_decode(const uint8_t *body, size_t length, const uint8_t oui[3], now_message_t *message);
