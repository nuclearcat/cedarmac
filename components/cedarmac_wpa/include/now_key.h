// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t bytes[24];
} now_key_t;

bool now_key_wrap(const uint8_t kek[16], const uint8_t lmk[16], now_key_t *out);
bool now_key_unwrap(const uint8_t kek[16], const now_key_t *in, uint8_t lmk[16]);
bool now_key_radio(const uint8_t pmk[16], const uint8_t lmk[16], uint8_t temporal[16]);
// Full protected action frame without the FCS. Use the plaintext only on success.
bool now_key_open(const uint8_t temporal[16], const uint8_t *frame, size_t len,
                  uint64_t pn, uint8_t *plain, size_t capacity);
