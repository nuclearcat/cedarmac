// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_netif.h"

typedef struct {
    uint64_t up_bytes, down_bytes;
    uint32_t up_packets, down_packets, errors, filtered;
    uint32_t leases, proxy, broadcasts, joins, disconnects;
} relay_counters_t;

typedef struct {
    relay_counters_t traffic;
    uint32_t local, gateway, mask, client, lease_seconds, connected_seconds;
    uint16_t port;
    bool joined, confirmed;
} relay_snapshot_t;

// The radio task updates traffic counters. The HTTPS task reads consistent
// snapshots and delegates link management to the application task.
void relay_snapshot(relay_snapshot_t *out);
void relay_reset_counters(void);
void relay_set_discovery(uint16_t port);
void relay_reconnect(void);

void admin_profile(char *data, size_t size);
void admin_override_port(uint16_t *port);
void admin_start(esp_netif_t *sta);

