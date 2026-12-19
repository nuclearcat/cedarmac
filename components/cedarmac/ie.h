// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>

// Keep the original ID and length with each value. The WPA supplicant
// consumes complete IEs. On truncation the unread tail is left in place.
typedef struct {
    const uint8_t *data;
    size_t left;
} ie_reader_t;

static inline const uint8_t *ie_next(ie_reader_t *reader)
{
    const uint8_t *ie = reader->data;
    if (reader->left < 2 || ie[1] > reader->left - 2) {
        return NULL;
    }
    size_t span = 2 + ie[1];
    reader->data += span;
    reader->left -= span;
    return ie;
}
