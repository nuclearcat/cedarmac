// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

enum {
    MAGIC = 0x52444544, HELLO = 1, PING, REPORT,
    LOST_MS = 2000,      // Then both sides return to the first channel
    HISTORY = 16,
};

static const uint8_t channels[] = {6, 1, 11, 3};
enum { CHANNELS = sizeof(channels) };

typedef struct {
    uint32_t magic, kind, seq;
    int32_t turnaround; // REPORT, cedarmac_time.h units, negative without a time
    // PING also carries an earlier result, so that the base can log the
    // measurements of a client that has no cable.
    uint32_t last_seq;
    int32_t last_trip;
    int16_t mark;       // Real distance in cm chosen by the user, or -1
    int8_t rssi;
    uint8_t reserved;
} message_t;
