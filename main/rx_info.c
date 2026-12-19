// SPDX-License-Identifier: MIT
#include "rx_info.h"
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
    // On the original ESP32 the MAC reports signal power with a 96 dB
    // bias. The noise floor is a separate, changing PHY measurement.
    info->rssi = (int)v[0] - 96;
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
    info->ant = v[23] >> 7;
}
