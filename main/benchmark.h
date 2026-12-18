// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

// Blocking, single-instance iPerf 2 receiver. Address and netmask are in
// network byte order. The port and time limit are in host byte order.
void benchmark_run(uint32_t address, uint32_t mask, uint16_t port, unsigned seconds);
