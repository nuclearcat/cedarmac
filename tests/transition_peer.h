// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

// Derive a second local address from the disposable test AP. The network
// name, PMK and subnet stay the same on both boards.
static inline void alternate(uint8_t mac[6])
{
    mac[0] |= 2;
    mac[5] ^= 0x40;
}
