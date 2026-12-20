// SPDX-License-Identifier: MIT
#include "measurement.h"
#include "dot11.h"
#include "ie.h"

enum {
    RADIO_REQUEST = 0, RADIO_REPORT = 1, LINK_REQUEST = 2, LINK_REPORT = 3,
    TPC_REPORT = 35, MEASURE_REQUEST = 38, MEASURE_REPORT = 39, BEACON = 5,
    PASSIVE = 0, TABLE = 2, INCAPABLE = 2, REFUSED = 4,
    BEACON_DETAIL = 2, DURATION_MANDATORY = 16, CLASS_24_GHZ = 81,
};

uint8_t measurement_rcpi(int8_t rssi)
{
    if (rssi >= 0) {
        return 255; // No receiver sample
    }
    return rssi <= -110 ? 0 : 2 * (110 + rssi);
}

size_t measurement_request(uint8_t out[RM_REQUEST_MAX], const measurement_request_t *r,
                           const uint8_t bssid[6], unsigned channel, int8_t power)
{
    out[0] = RM_ACTION;
    out[2] = r->dialog;
    if (r->type == CEDARMAC_MEASURE_LINK) {
        out[1] = LINK_REQUEST;
        out[3] = out[4] = power;
        return 5;
    }
    out[1] = RADIO_REQUEST;
    put16(out + 3, 0); // No repetitions
    out[5] = MEASURE_REQUEST;
    out[6] = 19;
    out[7] = r->token;
    out[8] = 0;
    out[9] = BEACON;
    out[10] = CLASS_24_GHZ;
    out[11] = channel;
    put16(out + 12, 0); // Start immediately
    put16(out + 14, r->duration_tu);
    out[16] = r->type == CEDARMAC_MEASURE_PASSIVE ? PASSIVE : TABLE;
    memcpy(out + 17, bssid, 6);
    memcpy(out + 23, (uint8_t[]){BEACON_DETAIL, 1, 0}, 3);
    return 26;
}

bool measurement_parse(measurement_request_t *r, const uint8_t *b, size_t n,
                       const uint8_t bssid[6], unsigned ch, const uint8_t *ssid, size_t size)
{
    if (n < 3 || b[0] != RM_ACTION || !b[2]) {
        return false;
    }
    *r = (measurement_request_t){.dialog = b[2]};
    if (b[1] == LINK_REQUEST && n >= 5) {
        r->type = CEDARMAC_MEASURE_LINK;
        return true;
    }
    if (b[1] != RADIO_REQUEST || n < 23 || b[5] != MEASURE_REQUEST ||
        b[6] != n - 7 || !b[7] || b[9] != BEACON) {
        return false;
    }
    r->token = b[7];
    r->type = b[16] == TABLE ? CEDARMAC_MEASURE_TABLE : CEDARMAC_MEASURE_PASSIVE;
    r->duration_tu = le16(b + 14);
    if (le16(b + 3) || (b[8] & ~DURATION_MANDATORY) || le16(b + 12) ||
        (b[16] != TABLE && b[16] != PASSIVE)) {
        r->reject = INCAPABLE;
    } else if (b[10] != CLASS_24_GHZ || (b[11] && b[11] != ch) ||
               (!is_broadcast(b + 17) && !same(b + 17, bssid)) ||
               (b[16] == PASSIVE && (!r->duration_tu || r->duration_tu > RM_MAX_DURATION_TU))) {
        r->reject = REFUSED;
    }
    ie_reader_t reader = {b + 23, n - 23};
    const uint8_t *ie;
    bool named = false, detail = false;
    while ((ie = ie_next(&reader))) {
        if (ie[0] == 0) {
            if (named || ie[1] > STA_MAX_SSID) {
                return false;
            }
            named = true;
            if (ie[1] && (ie[1] != size || memcmp(ie + 2, ssid, size))) {
                r->reject = REFUSED;
            }
        } else if (ie[0] == BEACON_DETAIL) {
            if (detail || ie[1] != 1) {
                return false;
            }
            detail = true;
            if (ie[2] != 0) {
                r->reject = INCAPABLE;
            }
        } else {
            r->reject = INCAPABLE;
        }
    }
    // Only the fixed fields are available. No beacon body is retained.
    if (!detail) {
        r->reject = INCAPABLE;
    }
    return !reader.left;
}

size_t measurement_reply(uint8_t out[RM_REPORT_MAX], const measurement_request_t *r,
                         const cedarmac_measurement_t *s)
{
    out[0] = RM_ACTION;
    out[2] = r->dialog;
    if (r->type == CEDARMAC_MEASURE_LINK) {
        out[1] = LINK_REPORT;
        out[3] = TPC_REPORT;
        out[4] = 2;
        out[5] = s->tx_power_dbm;
        out[6] = s->margin_db;
        out[7] = out[8] = 0; // No antenna selection
        out[9] = s->rcpi;
        out[10] = s->rsni;
        return 11;
    }
    out[1] = RADIO_REPORT;
    out[3] = MEASURE_REPORT;
    out[5] = r->token;
    out[6] = r->reject;
    out[7] = BEACON;
    if (r->reject || !s) {
        out[4] = 3;
        return 8;
    }
    out[4] = 29;
    out[8] = CLASS_24_GHZ;
    out[9] = s->channel;
    for (unsigned i = 0; i < 8; ++i) {
        out[10 + i] = s->start_tsf >> (8 * i);
    }
    put16(out + 18, s->duration_tu);
    out[20] = s->phy;
    out[21] = s->rcpi;
    out[22] = s->rsni;
    memcpy(out + 23, s->bssid, 6);
    out[29] = 0;
    put16(out + 30, s->parent_tsf);
    put16(out + 32, s->parent_tsf >> 16);
    return 34;
}

bool measurement_result(cedarmac_measurement_t *s, const uint8_t *b, size_t n,
                        const uint8_t bssid[6], unsigned ch)
{
    if (s->status != CEDARMAC_MEASURE_PENDING || n < 3 || b[0] != RM_ACTION || b[2] != s->token) {
        return false;
    }
    if (s->type == CEDARMAC_MEASURE_LINK) {
        if (n != 11 || b[1] != LINK_REPORT || b[3] != TPC_REPORT || b[4] != 2) {
            return false;
        }
        s->tx_power_dbm = (int8_t)b[5];
        s->margin_db = (int8_t)b[6];
        s->rcpi = b[9];
        s->rsni = b[10];
    } else {
        if (n < 8 || b[1] != RADIO_REPORT || b[3] != MEASURE_REPORT || b[4] != n - 5 ||
            b[5] != s->token || b[7] != BEACON) {
            return false;
        }
        if (n == 8) {
            s->status = (b[6] & INCAPABLE) ? CEDARMAC_MEASURE_INCAPABLE :
                        b[6] ? CEDARMAC_MEASURE_REFUSED : CEDARMAC_MEASURE_EMPTY;
            return true;
        }
        if (n < 34 || b[6] || b[8] != CLASS_24_GHZ || b[9] != ch || !same(b + 23, bssid)) {
            return false;
        }
        s->channel = b[9];
        s->start_tsf = 0;
        for (unsigned i = 0; i < 8; ++i) {
            s->start_tsf |= (uint64_t)b[10 + i] << (8 * i);
        }
        s->duration_tu = le16(b + 18);
        s->phy = b[20] & 127;
        s->rcpi = b[21];
        s->rsni = b[22];
        memcpy(s->bssid, b + 23, 6);
        s->parent_tsf = le16(b + 30) | ((uint32_t)le16(b + 32) << 16);
    }
    s->status = CEDARMAC_MEASURE_READY;
    return true;
}
