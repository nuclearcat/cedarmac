// SPDX-License-Identifier: MIT
// Emulator only. The phone is synthetic. Association, DHCP, event dispatch
// and UDP transmission run through the normal CedarMAC and lwIP paths.
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_smartconfig.h"
#include "smartconfig_ack.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "lwip/udp.h"
#include "idf_driver.h"
#include "rx_dma.h"
#include "rx_services.h"
#include "../../airkiss_vectors.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Android sender revision 370face1de6f22bfd9fc70abfc9e31d13c228d56,
// SSID "fixture", ESP Emulator v1.6.0 AP 26:0a:c4:00:00:01.
// The v1 phone on 10.0.2.17 exercises both unicast and broadcast replies.
static const uint16_t v1_emu[] = {
    515, 514, 513, 512, 265, 296, 232, 120, 297, 264, 194, 298, 137, 229,
    299, 200, 89, 300, 289, 282, 312, 142, 248, 301, 178, 248, 302, 248,
    56, 303, 74, 72, 313, 114, 265, 304, 201, 142, 305, 238, 190, 306,
    145, 212, 314, 268, 271, 307, 48, 79, 308, 268, 223, 309, 109, 152,
    315, 280, 95, 310, 170, 270, 311, 109, 280, 316, 232, 136, 317, 137,
};
static const uint16_t v2_emu[] = {
    1048, 1082, 1048, 1082, 98, 233, 362, 449, 583, 705, 837, 964, 128, 128,
    128, 94, 215, 336, 449, 637, 717, 883, 990, 129, 129, 129, 82, 233,
    347, 500, 615, 751, 886, 976, 130, 130, 130, 69, 206, 352, 484, 580,
    724, 838, 1016, 131, 131, 131, 86, 204, 346, 465, 591, 757, 846, 961,
    132, 132, 132, 67, 195, 368, 490, 602, 757, 853, 988, 133, 133, 133,
    112, 201, 343, 473, 613, 750, 856, 1014, 134, 134, 134, 103, 199, 342,
    461, 624, 724, 880, 1007, 135, 135, 135, 117, 219, 321, 452, 629, 746,
    889, 962, 136, 136, 136, 82, 225, 358, 472, 591, 767, 895, 987, 137,
    137, 137, 125, 193, 363, 469, 590, 747, 890, 1008,
};

static const uint16_t v1_psk[] = {
    515, 514, 513, 512, 233, 296, 291, 152, 297, 259, 194, 298, 137, 229,
    299, 200, 147, 300, 88, 250, 323, 142, 180, 301, 216, 248, 302, 248,
    56, 303, 74, 248, 324, 194, 265, 304, 201, 254, 305, 279, 286, 306,
    182, 276, 325, 284, 94, 307, 164, 207, 308, 161, 218, 309, 133, 168,
    326, 72, 174, 310, 57, 42, 311, 197, 63, 312, 44, 248, 327, 232,
    142, 313, 141, 239, 314, 75, 287, 315, 76, 264, 328, 153, 46, 316,
    238, 110, 317, 209, 175, 318, 48, 191, 319, 92, 63, 320, 141, 79,
    321, 138, 110, 322, 141,
};
static const uint16_t v2_psk[] = {
    1048, 1085, 1048, 1085, 114, 249, 363, 465, 582, 705, 837, 965, 128, 128,
    128, 95, 246, 372, 504, 623, 758, 832, 1005, 129, 129, 129, 65, 203,
    358, 480, 576, 720, 886, 964, 130, 130, 130, 88, 232, 380, 471, 622,
    737, 833, 967, 131, 131, 131, 65, 236, 342, 469, 622, 706, 851, 999,
    132, 132, 132, 64, 246, 342, 495, 601, 733, 835, 985, 133, 133, 133,
    126, 251, 367, 481, 587, 714, 893, 1019, 134, 134, 134, 88, 211, 338,
    450, 614, 754, 838, 993, 135, 135, 135, 104, 243, 381, 485, 597, 716,
    853, 1005, 136, 136, 136, 127, 229, 365, 459, 625, 729, 854, 1010, 137,
    137, 137, 116, 230, 327, 487, 638, 746, 883, 992, 138, 138, 138, 109,
    242, 331, 498, 610, 765, 881, 979, 139, 139, 139, 82, 225, 358, 472,
    591, 767, 895, 987, 140, 140, 140, 118, 223, 382, 458, 578, 736, 889,
    977,
};

typedef struct {
    const uint16_t *packets;
    size_t count;
    uint16_t port;
    uint8_t token;
} sender_t;

#define SENDER(array, port, token) {array, sizeof(array) / sizeof(*array), port, token}
static const sender_t senders[][2] = {
    [SC_TYPE_ESPTOUCH] = {SENDER(v1_emu, 18266, 16), SENDER(v1_psk, 18266, 27)},
    [SC_TYPE_ESPTOUCH_V2] = {SENDER(v2_emu, 38266, 2), SENDER(v2_psk, 38266, 2)},
    [SC_TYPE_AIRKISS] = {SENDER(air_open, 10000, 255), SENDER(air_psk, 10000, 63)},
};

static bool secure;
static atomic_bool inject;
static atomic_bool continuing;
static _Atomic smartconfig_type_t sender;
static atomic_uint acks, direct;
static unsigned step;
static EventGroupHandle_t result;
enum { GOT_IP = 1, ACKED = 2, JOINED = 4 };

void emu_station(bool enable);
void __real_idf_scan_tick(int64_t now);
void __real_idf_connected(const station_t *sta);

void __wrap_idf_connected(const station_t *sta)
{
    __real_idf_connected(sta);
    if (continuing) {
        // Exercise the station's normal Ethernet delivery callback. The
        // second AirKiss run has no more packets and uses broadcast only.
        uint8_t *data = malloc(sizeof(air_continuation));
        assert(data);
        memcpy(data, air_continuation, sizeof(air_continuation));
        sta->deliver((sta_ethernet_t){data, sizeof(air_continuation)});
    }
}

void __wrap_idf_scan_tick(int64_t now)
{
    __real_idf_scan_tick(now);
    if (!idf.scanning || idf.current != 1 || !atomic_exchange(&inject, false)) {
        return;
    }
    static uint8_t buffer[RX_PREFIX + 1200];
    uint8_t *word = buffer + RX_PREFIX;
    const uint8_t header[24] = {
        0x08, 1, 0, 0, 0x26,0x0a,0xc4,0,0,1, 2,0,0,0,0,2, 255,255,255,255,255,255,
    };
    memcpy(word + 4, header, sizeof(header));
    const sender_t *s = &senders[sender][secure];
    if (secure) {
        word[5] |= 0x40;
    }
    for (unsigned i = 0; i < s->count; ++i) {
        unsigned wire = s->packets[i] + (secure ? 80 : 64);
        word[0] = wire;
        word[1] = wire >> 8;
        word[4 + 22] = i << 4;
        word[4 + 23] = i >> 4;
        size_t len = RX_PREFIX + ((wire + 3) & ~3u);
        uint8_t *p = buffer;
        rx_services_read(&p, &len, 1, 0);
    }
}

err_t __real_udp_sendto_if(struct udp_pcb *, struct pbuf *, const ip_addr_t *, u16_t, struct netif *);

err_t __wrap_udp_sendto_if(struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr,
                           u16_t port, struct netif *net)
{
    if (port == 18266 || port == 38266 || port == 10000) {
        const sender_t *s = &senders[sender][secure];
        bool v1 = sender == SC_TYPE_ESPTOUCH;
        const uint8_t *data = p->payload;
        assert(port == s->port && p->len == (v1 ? 11 : 7));
        assert(data[0] == s->token && !memcmp(data + 1, net->hwaddr, 6));
        assert(!ip4_addr_isany_val(*netif_ip4_addr(net)));
        assert(!v1 || !memcmp(data + 7, &netif_ip4_addr(net)->addr, 4));
        if (ip4_addr_isbroadcast(ip_2_ip4(addr), net)) {
            atomic_fetch_add(&acks, 1);
        } else {
            assert((v1 || continuing) && ip4_addr_get_u32(ip_2_ip4(addr)) == PP_HTONL(0x0a000211));
            atomic_fetch_add(&direct, 1);
        }
    }
    return __real_udp_sendto_if(pcb, p, addr, port, net);
}

static void observe(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        const wifi_event_sta_connected_t *e = data;
        assert(e->authmode == (secure ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN));
        assert(e->ssid_len == 7 && !memcmp(e->ssid, "fixture", 7));
        xEventGroupSetBits(result, JOINED);
        return;
    }
    if (base == IP_EVENT) {
        xEventGroupSetBits(result, GOT_IP);
        return;
    }
    assert(base == SC_EVENT && id == step);
    ++step;
    if (id == SC_EVENT_SCAN_DONE) {
        atomic_store(&inject, true);
    } else if (id == SC_EVENT_GOT_SSID_PSWD) {
        smartconfig_event_got_ssid_pswd_t *e = data;
        assert(e->type == sender && e->bssid_set);
        assert(e->token == senders[sender][secure].token);
        assert(sc_send_ack_start(e->type, e->token, NULL) == ESP_ERR_INVALID_ARG);
        assert(sc_send_ack_start(e->type, e->token ^ 1, e->cellphone_ip) == ESP_ERR_INVALID_ARG);
        assert(sc_send_ack_start(SC_TYPE_ESPTOUCH_AIRKISS, e->token, e->cellphone_ip) == ESP_ERR_INVALID_ARG);
        if (sender == SC_TYPE_ESPTOUCH) {
            uint8_t other[4];
            memcpy(other, e->cellphone_ip, 4);
            other[3] ^= 1;
            assert(sc_send_ack_start(e->type, e->token, other) == ESP_ERR_INVALID_ARG);
            ESP_ERROR_CHECK(sc_send_ack_start(e->type, e->token, e->cellphone_ip));
        } else if (sender == SC_TYPE_ESPTOUCH_V2 || continuing) {
            sc_send_ack_stop();
            sc_send_ack_stop();
            ESP_ERROR_CHECK(sc_send_ack_start(e->type, e->token, e->cellphone_ip));
            ESP_ERROR_CHECK(sc_send_ack_start(e->type, e->token, e->cellphone_ip));
        }
        if (sender == SC_TYPE_ESPTOUCH_V2) {
            uint8_t reserved[33];
            ESP_ERROR_CHECK(esp_smartconfig_get_rvd_data(reserved, sizeof(reserved)));
            assert(!memcmp(reserved, "paired", 7));
        }
        assert(!strcmp((char *)e->ssid, "fixture"));
        assert(!strcmp((char *)e->password, secure ? "only-a-test" : ""));
        wifi_config_t cfg = {.sta = {.bssid_set = true, .channel = 1}};
        memcpy(cfg.sta.ssid, e->ssid, sizeof(e->ssid));
        memcpy(cfg.sta.password, e->password, sizeof(e->password));
        memcpy(cfg.sta.bssid, e->bssid, 6);
        ESP_ERROR_CHECK(esp_wifi_disconnect());
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
        ESP_ERROR_CHECK(esp_wifi_connect());
    } else if (id == SC_EVENT_SEND_ACK_DONE) {
        assert(atomic_load(&acks) == 30);
        assert(atomic_load(&direct) == (sender == SC_TYPE_ESPTOUCH || continuing ? 30 : 0));
        ESP_ERROR_CHECK(esp_smartconfig_stop());
        xEventGroupSetBits(result, ACKED);
    }
}

static void provision(smartconfig_type_t type, smartconfig_type_t phone)
{
    step = 0;
    sender = phone;
    continuing = !secure && type == SC_TYPE_AIRKISS;
    acks = 0;
    direct = 0;
    smartconfig_start_config_t cfg = SMARTCONFIG_START_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_smartconfig_set_type(type));
    if (type == SC_TYPE_ESPTOUCH_V2) {
        cfg.esp_touch_v2_enable_crypt = true;
        cfg.esp_touch_v2_key = "example-test-key";
    }
    ESP_ERROR_CHECK(esp_smartconfig_start(&cfg));
    assert(esp_smartconfig_start(&cfg) == ESP_FAIL);
    assert(esp_wifi_scan_start(NULL, false) == ESP_ERR_WIFI_STATE);
    assert(esp_wifi_scan_stop() == ESP_ERR_WIFI_STATE);
    // ESP Emulator 1.6.0 models protected data trailers differently from
    // ESP32 DMA. Verify WPA2 through key installation. The open fixture
    // covers DHCP and real lwIP ACK sends without modifying protected RX.
    EventBits_t expected = secure ? JOINED : JOINED | GOT_IP | ACKED;
    EventBits_t bits = xEventGroupWaitBits(result, expected, pdTRUE, pdTRUE, pdMS_TO_TICKS(18000));
    printf("TEST mode=%u sender=%u events=%u flags=%u broadcast=%u direct=%u\n", type, phone, step,
           (unsigned)bits, atomic_load(&acks), atomic_load(&direct));
    assert((bits & expected) == expected && step == (secure ? 3 : 4));
    ESP_ERROR_CHECK(esp_smartconfig_stop());
    ESP_ERROR_CHECK(esp_wifi_disconnect());
    ESP_ERROR_CHECK(esp_wifi_stop());
}

void app_main(void)
{
    emu_station(true);
    result = xEventGroupCreate();
    assert(result);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    assert(esp_netif_create_default_wifi_sta());
    ESP_ERROR_CHECK(esp_event_handler_register(SC_EVENT, ESP_EVENT_ANY_ID, observe, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, observe, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, observe, NULL));
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_start());
    sc_send_ack_stop();
    assert(sc_send_ack_start(SC_TYPE_ESPTOUCH, 0, (uint8_t[4]){0}) == ESP_ERR_INVALID_STATE);
    wifi_scan_config_t scan = {.channel = 1, .ssid = (uint8_t *)"fixture"};
    ESP_ERROR_CHECK(esp_wifi_scan_start(&scan, true));
    wifi_ap_record_t record;
    uint16_t count = 1;
    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_records(&count, &record));
    assert(count == 1 && !memcmp(record.bssid, (uint8_t[]){0x26,0x0a,0xc4,0,0,1}, 6));
    secure = record.authmode == WIFI_AUTH_WPA2_PSK;
    assert(secure || record.authmode == WIFI_AUTH_OPEN);
    provision(SC_TYPE_ESPTOUCH, SC_TYPE_ESPTOUCH);
    ESP_ERROR_CHECK(esp_wifi_start());
    provision(SC_TYPE_ESPTOUCH_V2, SC_TYPE_ESPTOUCH_V2);
    ESP_ERROR_CHECK(esp_wifi_start());
    provision(SC_TYPE_AIRKISS, SC_TYPE_AIRKISS);
    ESP_ERROR_CHECK(esp_wifi_start());
    provision(SC_TYPE_ESPTOUCH_AIRKISS, SC_TYPE_AIRKISS);
    ESP_ERROR_CHECK(esp_wifi_start());
    provision(SC_TYPE_ESPTOUCH_AIRKISS, SC_TYPE_ESPTOUCH);
    ESP_ERROR_CHECK(esp_wifi_deinit());
    puts(secure ? "SMARTCONFIG WPA2 PASS" : "SMARTCONFIG OPEN PASS");
}
