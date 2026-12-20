// SPDX-License-Identifier: MIT
// Emulator only. The phone is synthetic. Association, DHCP, event dispatch
// and UDP transmission run through the normal CedarMAC and lwIP paths.
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_smartconfig.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "lwip/udp.h"
#include "idf_driver.h"
#include "rx_dma.h"
#include "rx_services.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

// Android sender revision 370face1de6f22bfd9fc70abfc9e31d13c228d56,
// SSID "fixture", ESP Emulator v1.6.0 AP 26:0a:c4:00:00:01.
static const uint16_t v1_emu[] = {
    515, 514, 513, 512, 265, 296, 232, 120, 297, 264, 194, 298, 137, 229,
    299, 200, 149, 300, 235, 282, 312, 142, 180, 301, 216, 248, 302, 248,
    56, 303, 74, 72, 313, 114, 265, 304, 201, 142, 305, 238, 190, 306,
    145, 212, 314, 268, 271, 307, 48, 79, 308, 268, 223, 309, 109, 152,
    315, 280, 95, 310, 170, 270, 311, 109, 280, 316, 232, 136, 317, 137,
};

static atomic_bool inject;
static atomic_uint acks;
static unsigned step;
static EventGroupHandle_t result;
enum { GOT_IP = 1, ACKED = 2 };

void emu_station(bool enable);
void __real_idf_scan_tick(int64_t now);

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
    for (unsigned i = 0; i < sizeof(v1_emu) / sizeof(*v1_emu); ++i) {
        unsigned wire = v1_emu[i] + 64;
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
    if (port == 18266) {
        const uint8_t *data = p->payload;
        assert(p->len == 11 && data[0] == 16 && !memcmp(data + 1, net->hwaddr, 6));
        assert(!ip4_addr_isany_val(*netif_ip4_addr(net)));
        assert(!memcmp(data + 7, &netif_ip4_addr(net)->addr, 4));
        assert(ip4_addr_isbroadcast(ip_2_ip4(addr), net));
        atomic_fetch_add(&acks, 1);
    }
    return __real_udp_sendto_if(pcb, p, addr, port, net);
}

static void observe(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT) {
        xEventGroupSetBits(result, GOT_IP);
        return;
    }
    assert(base == SC_EVENT && id == step);
    ++step;
    if (id == SC_EVENT_SCAN_DONE) {
        atomic_store(&inject, true);
    } else if (id == SC_EVENT_GOT_SSID_PSWD) {
        const smartconfig_event_got_ssid_pswd_t *e = data;
        assert(e->type == SC_TYPE_ESPTOUCH && e->bssid_set);
        assert(!strcmp((char *)e->ssid, "fixture") && !e->password[0]);
        wifi_config_t cfg = {.sta = {.bssid_set = true, .channel = 1}};
        memcpy(cfg.sta.ssid, e->ssid, sizeof(e->ssid));
        memcpy(cfg.sta.bssid, e->bssid, 6);
        ESP_ERROR_CHECK(esp_wifi_disconnect());
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
        ESP_ERROR_CHECK(esp_wifi_connect());
    } else if (id == SC_EVENT_SEND_ACK_DONE) {
        assert(atomic_load(&acks) == 30);
        ESP_ERROR_CHECK(esp_smartconfig_stop());
        xEventGroupSetBits(result, ACKED);
    }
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
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, observe, NULL));
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_start());
    smartconfig_start_config_t cfg = SMARTCONFIG_START_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_smartconfig_set_type(SC_TYPE_ESPTOUCH));
    ESP_ERROR_CHECK(esp_smartconfig_start(&cfg));
    assert(esp_smartconfig_start(&cfg) == ESP_FAIL);
    assert(esp_wifi_scan_start(NULL, false) == ESP_ERR_WIFI_STATE);
    assert(esp_wifi_scan_stop() == ESP_ERR_WIFI_STATE);
    EventBits_t bits = xEventGroupWaitBits(result, GOT_IP | ACKED, pdTRUE, pdTRUE, pdMS_TO_TICKS(18000));
    printf("TEST events=%u flags=%u acks=%u\n", step, (unsigned)bits, atomic_load(&acks));
    assert(bits == (GOT_IP | ACKED) && step == 4);
    ESP_ERROR_CHECK(esp_smartconfig_stop());
    ESP_ERROR_CHECK(esp_wifi_stop());
    ESP_ERROR_CHECK(esp_wifi_deinit());
    puts("SMARTCONFIG PASS");
}
