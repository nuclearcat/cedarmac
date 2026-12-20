// SPDX-License-Identifier: MIT
#include "measurement.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t ap[6] = {2, 7, 3, 1, 4, 5};
static const uint8_t name[] = "lab";

static void link(void)
{
    measurement_request_t request = {.type = CEDARMAC_MEASURE_LINK, .dialog = 33}, parsed;
    uint8_t b[RM_REPORT_MAX];
    size_t n = measurement_request(b, &request, ap, 6, 17);
    assert(n == 5 && !memcmp(b, (uint8_t[]){5, 2, 33, 17, 17}, n));
    assert(measurement_parse(&parsed, b, n, ap, 6, name, 3));
    assert(parsed.type == request.type && parsed.dialog == request.dialog);
    assert(measurement_rcpi(-112) == 0 && measurement_rcpi(-110) == 0);
    assert(measurement_rcpi(-1) == 218 && measurement_rcpi(0) == 255);
    cedarmac_measurement_t sample = {.tx_power_dbm = 13, .margin_db = -3,
                                     .rcpi = measurement_rcpi(-51), .rsni = 255};
    n = measurement_reply(b, &parsed, &sample);
    assert(n == 11 && !memcmp(b, (uint8_t[]){5, 3, 33, 35, 2, 13, 253, 0, 0, 118, 255}, n));
    cedarmac_measurement_t result = {.type = request.type, .token = request.dialog};
    assert(measurement_result(&result, b, n, ap, 6));
    assert(result.status == CEDARMAC_MEASURE_READY && result.tx_power_dbm == 13 &&
           result.margin_db == -3 && result.rcpi == 118 && result.rsni == 255);
}

static void beacon(bool passive)
{
    measurement_request_t request = {.type = passive ? CEDARMAC_MEASURE_PASSIVE : CEDARMAC_MEASURE_TABLE,
                                     .dialog = 74, .token = 74, .duration_tu = passive ? 300 : 0};
    uint8_t b[RM_REPORT_MAX];
    size_t n = measurement_request(b, &request, ap, 6, 16);
    assert(n == 26 && b[0] == 5 && b[1] == 0 && b[5] == 38 && b[6] == 19 && b[9] == 5);
    measurement_request_t parsed;
    assert(measurement_parse(&parsed, b, n, ap, 6, name, 3));
    assert(!parsed.reject && parsed.duration_tu == request.duration_tu && parsed.type == request.type);
    cedarmac_measurement_t sample = {.phy = 7, .channel = 6, .start_tsf = UINT64_C(0x1122334455667788),
        .duration_tu = request.duration_tu, .rcpi = 112, .rsni = 255, .parent_tsf = 0xfedcba98};
    memcpy(sample.bssid, ap, 6);
    uint8_t reply[RM_REPORT_MAX];
    size_t len = measurement_reply(reply, &parsed, &sample);
    assert(len == 34 && reply[1] == 1 && reply[3] == 39 && reply[4] == 29);
    assert(reply[10] == 0x88 && reply[17] == 0x11 && reply[30] == 0x98 && reply[33] == 0xfe);
    cedarmac_measurement_t result = {.type = request.type, .token = 73};
    assert(!measurement_result(&result, reply, len, ap, 6));
    result.token = 74;
    assert(measurement_result(&result, reply, len, ap, 6));
    assert(result.start_tsf == sample.start_tsf && result.parent_tsf == sample.parent_tsf &&
           !memcmp(result.bssid, ap, 6) && result.channel == 6 && result.phy == 7 &&
           result.duration_tu == sample.duration_tu && result.rcpi == 112 && result.rsni == 255);
    assert(!measurement_result(&result, reply, len, ap, 6));

    b[6] += 5;
    memcpy(b + n, (uint8_t[]){0, 3, 'l', 'a', 'b'}, 5);
    assert(measurement_parse(&parsed, b, n + 5, ap, 6, name, 3) && !parsed.reject);
    len = measurement_reply(reply, &parsed, NULL);
    result.status = CEDARMAC_MEASURE_PENDING;
    assert(measurement_result(&result, reply, len, ap, 6) && result.status == CEDARMAC_MEASURE_EMPTY);
    assert(measurement_parse(&parsed, b, n + 5, ap, 11, name, 3) && parsed.reject);
    len = measurement_reply(reply, &parsed, NULL);
    result.status = CEDARMAC_MEASURE_PENDING;
    assert(measurement_result(&result, reply, len, ap, 6) && result.status == CEDARMAC_MEASURE_REFUSED);
}

int main(void)
{
    link();
    beacon(false);
    beacon(true);
    puts("PASS  Link, cached and passive beacon reports with timing, signal, empty and refused results");
}
