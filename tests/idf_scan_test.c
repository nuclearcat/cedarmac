// SPDX-License-Identifier: MIT
#include "idf_scan.h"
#include "idf_country.h"
#include "dot11.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t address[] = {2,2,2,2,2,2}, bssid[] = {2,1,2,3,4,5};
static wifi_scan_default_params_t defaults;

static void plans(void)
{
    assert(idf_scan_defaults(NULL, &defaults) == ESP_OK);
    idf_scan_plan_t plan;
    assert(idf_scan_plan(&defaults, NULL, &plan) == ESP_OK);
    assert(plan.channels == 0xffe && plan.active && plan.time.active.max == 120 &&
           plan.time.passive == 360 && plan.capacity == IDF_SCAN_LIMIT);
    wifi_scan_config_t c = {.channel = 13, .scan_type = WIFI_SCAN_TYPE_PASSIVE};
    assert(idf_scan_plan(&defaults, &c, &plan) == ESP_OK);
    assert(plan.channels == (1u << 13) && !plan.active);
    c.channel_bitmap.ghz_2_channels = 0x42;
    assert(idf_scan_plan(&defaults, &c, &plan) == ESP_ERR_INVALID_ARG);
    c.channel = 0;
    assert(idf_scan_plan(&defaults, &c, &plan) == ESP_OK && plan.channels == 0x42);
    c.channel_bitmap.ghz_2_channels = 1;
    assert(idf_scan_plan(&defaults, &c, &plan) == ESP_ERR_INVALID_ARG);
    c.channel_bitmap.ghz_2_channels = 0;
    c.home_chan_dwell_time = 29;
    assert(idf_scan_plan(&defaults, &c, &plan) == ESP_ERR_INVALID_ARG);
    c.home_chan_dwell_time = 30;
    c.scan_time.passive = 1501;
    assert(idf_scan_plan(&defaults, &c, &plan) == ESP_ERR_INVALID_ARG);
    c.scan_time.passive = 1500;
    c.scan_time.active.min = 121;
    assert(idf_scan_plan(&defaults, &c, &plan) == ESP_ERR_INVALID_ARG);
    wifi_scan_default_params_t custom = {.scan_time.active.max = 200};
    assert(idf_scan_defaults(&custom, &defaults) == ESP_OK);
    assert(idf_scan_plan(&defaults, &c, &plan) == ESP_OK);
    assert(plan.time.active.min == 121 && plan.time.active.max == 200);
    custom.max_offchan_duration_ms = 4500;
    assert(idf_scan_defaults(&custom, &defaults) == ESP_OK && defaults.max_offchan_duration_ms == 4500);
    custom.max_offchan_duration_ms = 4501;
    assert(idf_scan_defaults(&custom, &defaults) == ESP_ERR_INVALID_ARG);
    custom.max_offchan_duration_ms = 0;
    custom.scan_time.active.max = 2000;
    assert(idf_scan_defaults(&custom, &defaults) == ESP_ERR_INVALID_ARG);
    assert(defaults.scan_time.active.max == 200);
    puts("PASS  ESP-IDF scan channel bitmaps, dwell bounds and default restoration");
}

static void announce(void)
{
    station_t sta;
    assert(sta_init(&sta, address, "different", 6));
    sta.channel = 6;
    uint8_t f[180] = {FC_BEACON};
    memset(f + RA, 0xff, 6);
    memcpy(f + TA, bssid, 6);
    memcpy(f + ADDR3, bssid, 6);
    f[32] = 100;
    f[34] = 1;
    const uint8_t tags[] = {
        0, 4, 't', 'e', 's', 't', 1, 2, 0x82, 12, 3, 1, 6,
        221, 4, 0, 0x50, 0xf2, 4,
    };
    size_t n = 36 + sizeof(tags);
    memcpy(f + 36, tags, sizeof(tags));
    wifi_ap_record_t r;
    assert(idf_scan_record(&sta, f, n, -40, &r));
    assert(!strcmp((const char *)r.ssid, "test") && !memcmp(r.bssid, bssid, 6) &&
           r.phy_11b && r.phy_11g && !r.phy_11n && r.wps && r.authmode == WIFI_AUTH_OPEN);
    uint8_t country[] = {7, 6, 'D', 'E', 'I', 1, 13, 20};
    memcpy(f + n, country, sizeof(country));
    assert(idf_scan_record(&sta, f, n + 8, -40, &r));
    assert(!memcmp(r.country.cc, "DEI", 3) && r.country.nchan == 13 && r.country.max_tx_power == 20);
    memcpy(f + n + 8, country, sizeof(country));
    assert(idf_scan_record(&sta, f, n + 16, -40, &r) && !r.country.nchan);
    f[0] = FC_PROBE_RESP;
    assert(!idf_scan_record(&sta, f, n, -40, &r));
    memcpy(f + RA, address, 6);
    assert(idf_scan_record(&sta, f, n, -41, &r));
    sta.channel = 1;
    assert(!idf_scan_record(&sta, f, n, -41, &r));
    sta.channel = 6;
    f[34] |= 16;
    const uint8_t rsn[] = {
        48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0,
    };
    memcpy(f + n, rsn, sizeof(rsn));
    for (unsigned i = 1; i < sizeof(rsn); ++i) {
        assert(!idf_scan_record(&sta, f, n + i, -41, &r));
    }
    n += sizeof(rsn);
    assert(idf_scan_record(&sta, f, n, -41, &r));
    assert(r.authmode == WIFI_AUTH_WPA2_PSK && r.group_cipher == WIFI_CIPHER_TYPE_CCMP &&
           r.pairwise_cipher == WIFI_CIPHER_TYPE_CCMP);
    f[n - sizeof(rsn) + 2] = 0;
    assert(idf_scan_record(&sta, f, n, -41, &r) && r.authmode == WIFI_AUTH_UNKNOWN);
    f[n - sizeof(rsn) + 2] = 1;
    const uint8_t wpa[] = {221,22,0,80,242,1,1,0,0,80,242,2,1,0,0,80,242,2,1,0,0,80,242,2};
    memcpy(f + n, wpa, sizeof(wpa));
    n += sizeof(wpa);
    assert(idf_scan_record(&sta, f, n, -41, &r) && r.authmode == WIFI_AUTH_WPA_WPA2_PSK);
    f[n] = 45;
    f[n + 1] = 26;
    f[n + 28] = 61;
    f[n + 29] = 22;
    f[n + 30] = 6;
    f[n + 31] = 7;
    assert(idf_scan_record(&sta, f, n + 52, -41, &r) && r.phy_11n &&
           r.second == WIFI_SECOND_CHAN_BELOW && r.bandwidth == WIFI_BW40);
    puts("PASS  ESP-IDF beacon and probe validation, security records, malformed tags and HT40");
}

static void countries(void)
{
    wifi_country_t c;
    assert(!idf_country_code(NULL, true, &c));
    assert(!idf_country_code("", true, &c) && !idf_country_code("J", true, &c));
    assert(!idf_country_code("##", true, &c) && !idf_country_code("de", true, &c));
    assert(idf_country_code("US?", false, &c) && !memcmp(c.cc, "US ", 3));
    assert(idf_country_channels(&c) == 0x0ffe && c.max_tx_power == 30);
    assert(idf_country_code("JP", true, &c) && c.nchan == 14 && idf_country_channels(&c) == 0x3ffe);
    assert(idf_country_code("KR", false, &c) && c.max_tx_power == 23 && idf_country_ht40(&c));
    assert(idf_country_code("DEO", true, &c) && c.nchan == 13 && c.cc[2] == 'O');
    wifi_country_t user = c;
    user.schan = 0;
    assert(!idf_country_config(&user, &c));
    user.schan = 1;
    user.nchan = 0;
    assert(!idf_country_config(&user, &c));
    user.nchan = 14;
    assert(!idf_country_config(&user, &c));
    user.schan = user.nchan = 255;
    assert(!idf_country_config(&user, &c));
    user = c;
    user.policy = (wifi_country_policy_t)2;
    assert(!idf_country_config(&user, &c));
    uint8_t body[] = {'D', 'E', 'X', 1, 5, 18, 6, 8, 16, 0};
    assert(idf_country_record(body, sizeof(body), 6, &c));
    assert(c.schan == 6 && c.nchan == 8 && c.max_tx_power == 16);
    for (unsigned i = 0; i < sizeof(body); ++i) {
        assert(!idf_country_record(body, i, 6, &c));
    }
    body[9] = 1;
    assert(!idf_country_record(body, sizeof(body), 6, &c));
    body[9] = 0;
    body[6] = 5;
    assert(!idf_country_record(body, sizeof(body), 6, &c));
    body[6] = 36;
    assert(!idf_country_record(body, sizeof(body), 6, &c));
    assert(idf_country_record(body, sizeof(body), 1, &c));
    puts("PASS  SDK regulatory ranges, bounded custom plans and malformed Country IE triplets");
}

static void records(void)
{
    idf_scan_t scan = {0};
    idf_scan_plan_t plan;
    wifi_scan_config_t cfg = {.max_scan_ap_num = 3, .channel = 6, .show_hidden = true};
    assert(idf_scan_plan(&defaults, &cfg, &plan) == ESP_OK);
    assert(idf_scan_begin(&scan, &plan) == ESP_OK);
    wifi_ap_record_t r = {.bssid = {2}, .primary = 6, .rssi = -40};
    idf_scan_add(&scan, &r);
    memcpy(r.ssid, "name", 4);
    r.rssi = -42;
    idf_scan_add(&scan, &r);
    memset(r.ssid, 0, sizeof(r.ssid));
    r.rssi = -37;
    idf_scan_add(&scan, &r);
    assert(scan.count == 1 && scan.list[0].ssid[0] == 'n');
    for (unsigned i = 1; i <= 5; ++i) {
        r.bssid[5] = i;
        r.rssi = -70 + 8 * (int)i;
        idf_scan_add(&scan, &r);
    }
    assert(scan.count == 3 && scan.list[0].rssi == -30 && scan.list[2].rssi == -42);
    wifi_ap_record_t out[2];
    assert(idf_scan_fetch(&scan, out, NULL) == ESP_OK && out->rssi == -30 && scan.count == 2);
    uint16_t count = 1;
    assert(idf_scan_fetch(&scan, out, &count) == ESP_OK && out->rssi == -38 && count == 1);
    assert(!scan.list && !scan.count && idf_scan_fetch(&scan, out, NULL) == ESP_FAIL);
    cfg.show_hidden = false;
    cfg.ssid = (uint8_t *)"test";
    cfg.bssid = (uint8_t *)bssid;
    assert(idf_scan_plan(&defaults, &cfg, &plan) == ESP_OK);
    assert(idf_scan_begin(&scan, &plan) == ESP_OK);
    idf_scan_add(&scan, &r);
    memcpy(r.ssid, "test", 4);
    idf_scan_add(&scan, &r);
    memcpy(r.bssid, bssid, 6);
    r.primary = 5;
    idf_scan_add(&scan, &r);
    assert(!scan.count);
    r.primary = 6;
    idf_scan_add(&scan, &r);
    assert(scan.count == 1);
    idf_scan_clear(&scan);
    idf_scan_clear(&scan);
    puts("PASS  ESP-IDF scan filters, hidden names, strongest BSSIDs and result ownership");
}

int main(void)
{
    plans();
    countries();
    announce();
    records();
}
