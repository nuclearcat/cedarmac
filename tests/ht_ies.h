// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Two-stream HT40 AP on channel 13, secondary below. WMM AC_BK before AC_BE.
static const uint8_t ht_ies[] = {
    45, 26, 0x6e, 0, 3, 0xff, 0xff,
    [28] = 61, 22, 13, 7,
    [52] = 221, 24, 0, 0x50, 0xf2, 2, 1, 1, 0x80, 0,
    0x27, 0xa4, 0, 0, 0x03, 0xa4, 0, 0,
    0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0,
};
