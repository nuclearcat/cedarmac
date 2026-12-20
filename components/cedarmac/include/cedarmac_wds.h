// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>

enum { CEDARMAC_WDS_CLIENTS = 8 };
typedef struct {
    // One to eight distinct unicast MAC addresses on the Ethernet side.
    uint8_t clients[CEDARMAC_WDS_CLIENTS][6];
    uint8_t count;
    // Borrowed Ethernet II frame, no FCS. Copy to a nonblocking queue
    // before returning from the Wi-Fi task. Keep arg valid through stop.
    void (*receive)(void *arg, const uint8_t *frame, size_t len);
    void *arg;
} cedarmac_wds_config_t;
