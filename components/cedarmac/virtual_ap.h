// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The two APs share one IP stack. Restrict each port to its local IPv4
// services, including DHCP and ARP. Addresses are in network byte order.
bool virtual_ap_local(const uint8_t *frame, size_t length, uint32_t ip, uint32_t mask, bool incoming);
