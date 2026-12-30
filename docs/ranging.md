# Precise frame times

The ESP32-S2, ESP32-S3 and ESP32-C3 record when each OFDM frame arrives,
when each transmitted frame leaves and when its ACK arrives. [`cedarmac_time.h`](../components/cedarmac/include/cedarmac_time.h)
exposes them in units of 1/640 µs (1.5625 ns). No FTM session is needed.
The original ESP32 has no known equivalent, and the calls return false.
On the ESP32-S3 and ESP32-C3, `cedarmac_rx_ack_time()` also gives the time
this chip's own ACK left.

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

**No distance has been measured yet.** The boards stayed in place in every
test on this page. The
round trip includes the frame's airtime, the responder's turnaround and
fixed antenna and circuit delays. Calibrate at a known distance first.
Reflections also lengthen the path. A responder can lie about its timing,
so do not use this alone for access control.

## Two boards with their own clocks

A responder that times both the ping and its ACK removes the 1 µs step
without any fitting. The [ranging test](../tests/ranging/main/ranging.c) pings
over ESP-NOW. The base reports its turnaround, which is subtracted from the
round trip. With an ESP32-S3 measuring and an ESP32-C3 as the base, side by
side:

- All 750 pings were timed.
- The turnaround varied by most of a microsecond and cancelled out.
- One ping varied by 1.0 m (standard deviation), averages of 20 by 0.26 m.
- The remaining constant was 890 units. It contains fixed delays and must be
  calibrated for each pair of boards.

Both boards change channel after each exchange, in the order 6, 1, 11, 3. If
no ACK arrives, the client tries the next channel, in case the base heard the
ping, then the same channel again, and then all of them. After two seconds without contact both return to channel 6.
The boards completed about 100 exchanges per second. After a deliberate
silence of three seconds they met again within 0.1 seconds. The constant
differed by up to 2.8 units (0.7 m) between channels, so calibrate each
channel separately. Averages of 20 exchanges on each of the four channels
varied by 0.23 m.

```sh
cd tests/ranging
idf.py -B build-s3 -D IDF_TARGET=esp32s3 -D SDKCONFIG=build-s3/sdkconfig build
echo CONFIG_RANGING_BASE=y > base.defaults
idf.py -B build-c3 -D IDF_TARGET=esp32c3 -D SDKCONFIG=build-c3/sdkconfig \
    -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;base.defaults" build
```

## Register format

Times come from fields ESP-IDF's FTM code uses. These are the ESP32-S2's.
The ESP32-S3 and ESP32-C3 hold the fine receive correction in word 7, their
own ACK's departure in words 9 and 10, and the transmit fields 16 bytes later:

- Receive vector: microseconds in word 3, 80 MHz tick in word 2 bits
  24–30, fine correction in word 6 bits 20–30.
- Transmit queue, relative to PLCP1: departure microseconds at `+0x30`,
  departure tick in `+0x34` bits 0–6. The ACK's microseconds combine
  `+0x34` bits 14–31 with `+0x38` bits 18–31. Its tick is in `+0x38` bits
  0–6 and its fine correction in bits 7–17.
- Fine corrections above 1023 count down from 2048. Add the magnitude.
  Subtracting it instead raised the measured noise from 1.5 to 14 ns.
