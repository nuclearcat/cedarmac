// SPDX-License-Identifier: MIT
#include "idf_driver.h"
#include "dot11.h"
#include "ie.h"
#include "wifi_rate.h"

static bool enabled(wifi_interface_t role)
{
    return role == WIFI_IF_STA ? idf_station() : role == WIFI_IF_AP && idf_ap();
}

static bool allowed_rate(wifi_interface_t role, int mode)
{
    return !(mode == WIFI_PHY_MODE_11B && idf.disable_11b[role]) &&
           !(mode == WIFI_PHY_MODE_HT20 && !(idf.protocol[role] & WIFI_PROTOCOL_11N));
}

esp_err_t idf_tx_config(wifi_interface_t role, const wifi_tx_rate_config_t *cfg, bool rate_only)
{
    if ((unsigned)role > WIFI_IF_AP) {
        return ESP_ERR_WIFI_IF;
    }
    if (idf.started && !rate_only) {
        return ESP_ERR_WIFI_NOT_STOPPED;
    }
    if (!cfg || !wifi_rate_valid(cfg)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!allowed_rate(role, cfg->phymode)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    // The radio worker copies the rate into each submission. A pending
    // transmission and its completion keep the original rate.
    idf.tx_rate[role] = cfg->rate;
    return ESP_OK;
}

static bool discovery(const uint8_t *frame, size_t length)
{
    unsigned fixed = HEADER + (frame[0] == FC_PROBE_REQ ? 0 : 12);
    if (length < fixed) {
        return false;
    }
    ie_reader_t tags = {frame + fixed, length - fixed};
    const uint8_t *tag;
    while ((tag = ie_next(&tags))) {
        if ((tag[0] == 3 && (tag[1] != 1 || tag[2] != idf.current)) ||
            (tag[0] == 61 && (tag[1] != 22 || tag[2] != idf.current))) {
            return false;
        }
    }
    return !tags.left;
}

static bool valid(wifi_interface_t role, const idf_frame_t *input, const uint8_t *bssid)
{
    const uint8_t *p = input->bytes;
    if (!p || input->len < HEADER || input->len > IDF_RAW_MAX ||
        !same(p + TA, idf.mac[role]) || same(p + RA, (uint8_t[6]){0}) ||
        (p[SEQUENCE] & 15) || (p[1] & ~(TO_DS | FROM_DS))) {
        return false;
    }
    if (role == WIFI_IF_STA && bssid && !input->system_sequence) {
        return false;
    }
    if (role == WIFI_IF_AP && !input->system_sequence) {
        wifi_sta_list_t clients;
        if (idf_clients(&clients, NULL, NULL) != ESP_OK || clients.num) {
            return false;
        }
    }
    if (p[0] == FC_DATA) {
        if (role == WIFI_IF_STA) {
            return bssid ? p[1] == TO_DS && same(p + RA, bssid) : !p[1] || p[1] == TO_DS;
        }
        return p[1] == FROM_DS && ((p[RA] & 1) ||
               idf_clients(NULL, p + RA, &(uint16_t){0}) == ESP_OK);
    }
    if (p[1]) {
        return false;
    }
    switch (p[0]) {
    case FC_PROBE_REQ:
        return discovery(p, input->len);
    case FC_BEACON:
    case FC_PROBE_RESP:
        return same(p + ADDR3, p + TA) && (p[0] != FC_BEACON || is_broadcast(p + RA)) &&
               discovery(p, input->len);
    case FC_ACTION:
        return input->len > HEADER;
    default:
        return false;
    }
}

// Only one submission can own slot 3. Keep its completion route until
// hardware release even if a visit is cancelled before its interrupt.
static bool managed;

static esp_err_t transmit(wifi_interface_t role, const idf_frame_t *input, bool action, bool no_ack)
{
    if (idf.transmitting) {
        return ESP_ERR_WIFI_STATE;
    }
    wifi_phy_rate_t rate = idf.tx_rate[role];
    if (rate == WIFI_PHY_RATE_MAX) {
        rate = idf.disable_11b[role] ? WIFI_PHY_RATE_6M : WIFI_PHY_RATE_1M_L;
    }
    if (!allowed_rate(role, wifi_rate_mode(rate))) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    idf_tx_t request = {.role = role, .rate = rate, .frame = *input, .no_ack = no_ack};
    esp_err_t err = idf_radio_send(&request);
    if (err == ESP_OK) {
        idf.transmitting = true;
        managed = action;
    }
    return err;
}

esp_err_t idf_tx_submit(wifi_interface_t role, const idf_frame_t *input, const uint8_t *bssid)
{
    if (!enabled(role)) {
        return ESP_ERR_WIFI_IF;
    }
    if (idf.connecting || idf.roaming || idf.ap_target || idf.scanning ||
        ((idf_visit_busy() || idf.current != idf.home) && !idf_visit_raw(role)) ||
        idf.transmitting) {
        return ESP_ERR_WIFI_STATE;
    }
    if (!input || !valid(role, input, bssid) ||
        (idf.current != idf.home && input->bytes[0] != FC_ACTION)) {
        return ESP_ERR_INVALID_ARG;
    }
    return transmit(role, input, false, false);
}

esp_err_t idf_tx_action(wifi_interface_t role, const uint8_t *frame, int length, bool no_ack)
{
    const idf_frame_t input = {.bytes = frame, .len = length, .system_sequence = true};
    return transmit(role, &input, true, no_ack);
}

void idf_tx_complete(wifi_interface_t role, wifi_phy_rate_t rate, uint8_t *frame,
                     size_t length, bool success)
{
    idf.transmitting = false;
    if (managed) {
        managed = false;
        idf_visit_tx_done(success);
    } else if (idf.tx_done) {
        // ESP32 reports the low byte of the body length even for a
        // complete long frame. The caller must retain its input length.
        esp_80211_tx_info_t info = {
            .des_addr = frame + RA, .src_addr = frame + TA, .ifidx = role, .data = frame,
            .data_len = (uint8_t)(length - HEADER), .rate = rate,
            .tx_status = success ? WIFI_SEND_SUCCESS : WIFI_SEND_FAIL,
        };
        idf.tx_done(&info);
    }
}
