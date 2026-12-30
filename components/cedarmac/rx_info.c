// SPDX-License-Identifier: MIT
#include "rx_info.h"
#include "rx_dma.h"
#include <string.h>

static int8_t noise_floor;

void rx_info_set_noise(int dbm)
{
    noise_floor = dbm;
}

void rx_info(wifi_pkt_rx_ctrl_t *info, const uint8_t *v, uint8_t channel,
             uint8_t secondary, unsigned members)
{
    memset(info, 0, sizeof(*info));
    // The original ESP32 reports signal power with a 96 dB bias, the S2
    // in dBm. The noise floor is a separate, changing PHY measurement.
    info->rssi = rx_rssi(v);
    info->rate = v[1] & 31;
    info->sig_mode = v[1] >> 6;
    if (info->sig_mode == 1) {
        info->mcs = v[4] & 127;
        info->cwb = v[4] >> 7;
        info->smoothing = v[7] & 1;
        info->not_sounding = (v[7] >> 1) & 1;
        info->aggregation = (v[7] >> 3) & 1;
        info->stbc = (v[7] >> 4) & 3;
        info->fec_coding = (v[7] >> 6) & 1;
        info->sgi = v[7] >> 7;
    }
    info->noise_floor = noise_floor;
    info->ampdu_cnt = info->aggregation ? members : 0;
    info->channel = channel;
    // HT Operation encodes the lower channel as 3. The public API uses 2.
    info->secondary_channel = secondary == 3 ? WIFI_SECOND_CHAN_BELOW :
                              secondary == 1 ? WIFI_SECOND_CHAN_ABOVE : WIFI_SECOND_CHAN_NONE;
    info->timestamp = v[12] | (v[13] << 8) | (v[14] << 16) | ((uint32_t)v[15] << 24);
#ifdef CONFIG_IDF_TARGET_ESP32S2
    info->ant = v[27] >> 7;
#else
    info->ant = v[23] >> 7;
#endif
}

bool rx_time(const uint8_t *v, uint64_t *time)
{
#ifdef CONFIG_IDF_TARGET_ESP32S2
    // DSSS and CCK frames leave stale or random values in these fields.
    bool ofdm = v[1] >> 6 || (v[1] & 31) >= 8;
    unsigned tick = v[11] & 127;
    if (!ofdm || tick >= 80) {
        return false;
    }
    uint32_t us = v[12] | (v[13] << 8) | (v[14] << 16) | ((uint32_t)v[15] << 24);
    // A signed 11-bit correction, of which the magnitude is added.
    unsigned fine = (v[26] >> 4) | ((v[27] & 127) << 4);
    if (fine > 1023) {
        fine = 2048 - fine;
    }
    // ESP-IDF subtracts 20.8 us, close to the 20 us legacy preamble.
    const uint64_t span = (uint64_t)CEDARMAC_TIME_PER_US << 32, preamble = 13312;
    uint64_t t = (uint64_t)us * CEDARMAC_TIME_PER_US + tick * 8 + fine;
    *time = (t + span - preamble) % span;
    return true;
#else
    (void)v;
    (void)time;
    return false;
#endif
}

unsigned rx_wire_length(const uint8_t *word)
{
    return word[0] | ((word[1] & 15u) << 8);
}

static size_t aligned(size_t n)
{
    return (n + 3) & ~(size_t)3;
}

bool rx_layout(const uint8_t *bytes, size_t len, rx_layout_t *layout)
{
    if (!bytes || len < RX_PREFIX + 8 || len > RX_MAX_PPDU) {
        return false;
    }
    const uint8_t *data = bytes + RX_PREFIX;
    size_t available = len - RX_PREFIX;
    if (!(bytes[7] & 8)) {
        unsigned wire = rx_wire_length(data);
        if (data[3] || wire < 8 || available > aligned(wire)) {
            return false;
        }
        size_t removed = aligned(wire) - available;
        if (removed && (!(data[5] & 0x40) || (removed != 4 && removed != 8))) {
            return false;
        }
        layout->offsets[0] = 0;
        layout->count = 1;
        layout->stripped = removed != 0;
        return true;
    }
    // Only local frames can have been decrypted by the receiver.
    bool local = bytes[3] & 0x30;
    layout->count = 0;
    layout->stripped = local;
    for (size_t pos = 0; pos < available; ) {
        if (layout->count == 64 || available - pos < 30) {
            return false;
        }
        const uint8_t *word = data + pos;
        size_t removed = local && (word[5] & 0x40) ? 8 : 0;
        unsigned wire = rx_wire_length(word);
        if (wire < 30 + removed || aligned(wire - removed) > available - pos) {
            return false;
        }
        layout->offsets[layout->count++] = pos;
        pos += aligned(wire - removed);
    }
    return true;
}
