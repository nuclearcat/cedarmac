// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

// Data frames without HT Control. Address 4, when present, precedes QoS.
static inline size_t data_address_end(const uint8_t *f)
{
#ifdef CONFIG_CEDARMAC_WDS
    if ((f[1] & 3) == 3) {
        return 30;
    }
#else
    (void)f;
#endif
    return 24;
}

static inline size_t data_header_size(const uint8_t *f)
{
    return data_address_end(f) + (f[0] == 0x88 ? 2 : 0);
}
