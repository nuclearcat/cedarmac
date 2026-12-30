# Precise frame times

The ESP32-S2 records when each OFDM frame arrives, when each transmitted
frame leaves and when its ACK arrives. [`cedarmac_time.h`](../components/cedarmac/include/cedarmac_time.h)
exposes them in units of 1/640 µs (1.5625 ns). No FTM session is needed.
The original ESP32 has no known equivalent, and both calls return false.

```c
static void on_frame(void *buffer, wifi_promiscuous_pkt_type_t type)
{
    uint64_t arrival;
    if (cedarmac_rx_time(&arrival)) { /* inside the callback only */ }
}

static void on_sent(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    uint64_t sent, acked;
    if (cedarmac_tx_time(&sent, &acked)) {
        int64_t round_trip = cedarmac_time_diff(acked, sent);
    }
}
```

802.11b rates have no valid fraction, so the calls return false. ESP-NOW
defaults to 1 Mbps. Select 6 Mbps or faster with
`esp_now_set_peer_rate_config()`.

## Measured noise

An ESP32-PICO-V3-02 responder starts each ACK on its own 1 µs clock edge,
so a raw round trip varies by a full microsecond. After fitting that grid
and the clock drift over 300 exchanges, the remaining spread was 1.2 to
2.8 ns. Broadcast arrivals from the same board had 5.3 to 6.6 ns with
CedarMAC and 5.5 to 5.9 ns with ESP-IDF's driver on the same S2, which
points at the transmitter.

**No distance has been measured yet.** The boards stayed in place. The
round trip includes the frame's airtime, the responder's turnaround and
fixed antenna and circuit delays. Calibrate at a known distance first.
Reflections also lengthen the path. A responder can lie about its timing,
so do not use this alone for access control.

A responder with its own frame times, such as a second ESP32-S2, removes
the 1 µs step without any fitting. ESP-IDF's libraries contain the same
timestamp functions for the ESP32-S3 and ESP32-C3.

## Register format

Times come from fields ESP-IDF's FTM code uses:

- Receive vector: microseconds in word 3, 80 MHz tick in word 2 bits
  24–30, fine correction in word 6 bits 20–30.
- Transmit queue, relative to PLCP1: departure microseconds at `+0x30`,
  departure tick in `+0x34` bits 0–6. The ACK's microseconds combine
  `+0x34` bits 14–31 with `+0x38` bits 18–31. Its tick is in `+0x38` bits
  0–6 and its fine correction in bits 7–17.
- Fine corrections above 1023 count down from 2048. Add the magnitude.
  Subtracting it instead raised the measured noise from 1.5 to 14 ns.
