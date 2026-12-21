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

// The AP checks the fourth address against its route table separately.
// All four-address transmissions are between unicast radio peers.
static inline bool ap_data_direction(const uint8_t *f, bool uplink)
{
    unsigned ds = f[1] & 3;
#ifdef CONFIG_CEDARMAC_AP_WDS
    if (ds == 3) {
        return !(f[4] & 1);
    }
#endif
    return ds == (uplink ? 1 : 2);
}

// A continuation has no second LLC/SNAP header. Its final piece can
// consist of a single byte. Only unicast data can use this exception.
static inline size_t data_min_body(const uint8_t *f)
{
#ifdef CONFIG_CEDARMAC_FRAGMENT
    if ((f[0] == 8 || f[0] == 0x88) && !(f[4] & 1) && (f[22] & 15)) {
        return 1;
    }
#else
    (void)f;
#endif
    return 8;
}

static inline size_t data_header_size(const uint8_t *f)
{
    return data_address_end(f) + (f[0] == 0x88 ? 2 : 0);
}
