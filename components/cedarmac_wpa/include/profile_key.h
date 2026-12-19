// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Accept ESP-IDF's fixed-width field. A full field denotes a hex PSK.
bool profile_key(const char *ssid, const uint8_t password[64], uint8_t key[32]);
