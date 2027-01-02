// SPDX-License-Identifier: MIT
#include "profile.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#ifdef RELAY_MANAGED
#include "admin.h"
#elif defined(RELAY_SAVED_PROFILE)
#include "../relay.local.h"
#endif

enum { HEADER = 5, KEYS = 2 * 64, LIMIT = 2 * (HEADER + 2 * 32) + KEYS };
static const char digits[] = "0123456789abcdef";

// The final 128 digits are two 256-bit WPA2 keys in ESP-IDF hex format.
static bool parse(const char *line, wifi_config_t *sta, wifi_config_t *ap, uint16_t *port)
{
    size_t n = strlen(line);
    if (n < 2 * (HEADER + 2) + KEYS || n > LIMIT || n % 2 || strspn(line, digits) != n) {
        return false;
    }
    uint8_t data[HEADER + 64];
    size_t size = (n - KEYS) / 2;
    for (size_t i = 0; i < size; ++i) {
        data[i] = 16 * (strchr(digits, line[2 * i]) - digits) +
                  (strchr(digits, line[2 * i + 1]) - digits);
    }
    unsigned a = data[3], b = data[4];
    *port = (data[1] << 8) | data[2];
    if (!data[0] || data[0] > 11 || *port == 67 || *port == 68 || !a || a > 32 || !b || b > 32 ||
        size != HEADER + a + b || memchr(data + HEADER, 0, a + b) ||
        (a == b && !memcmp(data + HEADER, data + HEADER + a, a))) {
        return false;
    }
    memcpy(sta->sta.ssid, data + HEADER, a);
    memcpy(ap->ap.ssid, data + HEADER + a, b);
    memcpy(sta->sta.password, line + n - KEYS, 64);
    memcpy(ap->ap.password, line + n - 64, 64);
    sta->sta.channel = ap->ap.channel = data[0];
    sta->sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    ap->ap.ssid_len = b;
    ap->ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap->ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    ap->ap.max_connection = 1;
    return true;
}

void relay_profile(wifi_config_t *sta, wifi_config_t *ap, uint16_t *discovery_port)
{
#ifdef RELAY_MANAGED
    char wire[LIMIT + 1] = {0};
    admin_profile(wire, sizeof(wire));
    bool valid = parse(wire, sta, ap, discovery_port);
    explicit_bzero(wire, sizeof(wire));
    ESP_ERROR_CHECK(valid ? ESP_OK : ESP_ERR_INVALID_ARG);
    admin_override_port(discovery_port);
#elif defined(RELAY_SAVED_PROFILE)
    ESP_ERROR_CHECK(parse(saved_profile, sta, ap, discovery_port) ? ESP_OK : ESP_ERR_INVALID_ARG);
#else
    for (;;) {
        puts("CedarMAC IPv4 relay USB v1");
        char line[LIMIT + 1] = {0};
        size_t len = 0;
        for (;;) {
            char c;
            if (read(STDIN_FILENO, &c, 1) != 1) {
                vTaskDelay(1);
                continue;
            }
            if (c == '\n' || c == '\r') {
                break;
            }
            if (len < sizeof(line)) {
                line[len++] = c;
            }
        }
        bool ok = len <= LIMIT && !memchr(line, 0, len) && parse(line, sta, ap, discovery_port);
        explicit_bzero(line, sizeof(line));
        if (ok) {
            return;
        }
    }
#endif
}
