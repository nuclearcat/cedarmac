// SPDX-License-Identifier: MIT
// ESP Emulator 1.6.0 supplies a four-byte zero FCS placeholder. ESP32 DMA
// removes the FCS and rounds the MPDU to a word. Limit the adjustment to
// the virtual station test and leave the real decoder and contents intact.
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "rx_dma.h"

static atomic_bool virtual_sta;
static atomic_uint adjusted;

void emu_station(bool enable)
{
    atomic_store(&virtual_sta, enable);
    if (!enable) {
        printf("ADJUSTED %u\n", atomic_load(&adjusted));
    }
}

bool __real_rx_unpack(const uint8_t *bytes, size_t len, rx_member_t deliver);

bool __wrap_rx_unpack(const uint8_t *bytes, size_t len, rx_member_t deliver)
{
    if (atomic_load(&virtual_sta) && bytes && len >= RX_PREFIX + 4 + 24 &&
        !(bytes[7] & 8) && !(bytes[RX_PREFIX + 5] & 0x40)) {
        const uint8_t *status = bytes + RX_PREFIX;
        size_t wire = status[0] | ((status[1] & 15u) << 8);
        if (len == RX_PREFIX + 4 + wire && !memcmp(bytes + len - 4, "\0\0\0\0", 4)) {
            len = RX_PREFIX + ((wire + 3) & ~(size_t)3);
            atomic_fetch_add(&adjusted, 1);
        }
    }
    return __real_rx_unpack(bytes, len, deliver);
}
