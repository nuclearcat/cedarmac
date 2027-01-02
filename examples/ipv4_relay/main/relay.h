// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// IPv4 addresses and port numbers are in host byte order.
typedef struct {
    uint8_t station[6], ap[6], client[6];
    uint32_t local, mask, gateway;
    uint16_t discovery_port; // Zero disables UDP broadcast forwarding.
} relay_link_t;

typedef struct {
    // Only a matching DHCPACK installs an address. The first use of that
    // address by the associated client enables proxy ARP.
    uint32_t address;
    int64_t expires;
    bool confirmed;
    uint32_t xid, requested;
    int64_t sent;
    uint8_t pending;
} relay_lease_t;

typedef enum {
    RELAY_LOCAL, // pass the original packet to the station stack
    RELAY_DROP,
    RELAY_TO_AP,     // send rewritten Ethernet to the one client
    RELAY_TO_LAN,    // send rewritten Ethernet through the station
    RELAY_TO_IP,     // resolve the IPv4 next hop with the station's lwIP ARP table
    RELAY_PROXY,     // send a 42-byte ARP reply through the station
    RELAY_DISCOVERY_TO_LAN, // send the selected UDP broadcast through the station
    RELAY_BROADCAST, // send the selected UDP broadcast to the client and local stack
} relay_action_t;

bool relay_bound(const relay_lease_t *lease, int64_t now_ms);

// The caller clears the lease whenever the upstream network or associated
// client changes. The radio provides one writable Ethernet II frame per call.
relay_action_t relay_frame(const relay_link_t *link, relay_lease_t *lease, bool from_client,
                           uint8_t *frame, size_t len, int64_t now_ms);
