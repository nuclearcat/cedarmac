// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Precise receive times count 1/640 us (1.5625 ns, 0.47 m at the speed of
// light) on the radio's own clock. They wrap with its 32-bit microsecond
// counter every 71.6 minutes, at CEDARMAC_TIME_SPAN.
#define CEDARMAC_TIME_PER_US 640u
#define CEDARMAC_TIME_SPAN ((uint64_t)CEDARMAC_TIME_PER_US << 32)

// Arrival time of the frame being delivered. Call only from inside the
// promiscuous receive callback. Frames of one A-MPDU share a time. Returns
// false for 802.11b rates and on chips without the hardware (the original
// ESP32). docs/ranging.md covers accuracy and antenna delay.
bool cedarmac_rx_time(uint64_t *time);

// Departure of an ESP-NOW frame and arrival of its ACK, both at the start
// of the frame. Call only from inside the ESP-NOW send callback, for a
// delivered unicast frame. Send at an OFDM rate (6 Mbps or MCS0 and up).
// Returns false for 802.11b rates and on the original ESP32.
bool cedarmac_tx_time(uint64_t *sent, uint64_t *acked);

// Departure of the ACK this chip sent for the frame being delivered. With
// cedarmac_rx_time() it gives the exact turnaround. Call only from inside
// the promiscuous receive callback. Waits about 50 us for the hardware.
// Returns false if no ACK was sent, for 802.11b rates, while CSI is
// enabled, and on chips other than the ESP32-S3 and ESP32-C3.
bool cedarmac_rx_ack_time(uint64_t *time);

// Later minus earlier, across a wrap. Valid for spans under 35 minutes.
static inline int64_t cedarmac_time_diff(uint64_t later, uint64_t earlier)
{
    uint64_t d = (later + CEDARMAC_TIME_SPAN - earlier) % CEDARMAC_TIME_SPAN;
    return d > CEDARMAC_TIME_SPAN / 2 ? (int64_t)d - (int64_t)CEDARMAC_TIME_SPAN : (int64_t)d;
}

#ifdef __cplusplus
}
#endif
