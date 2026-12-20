// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The public ESPTouch v2 header specifies the exact plaintext size.
bool esptouch_decrypt(const uint8_t key[16], const uint8_t iv[16],
                      uint8_t *data, size_t size, size_t plain);
