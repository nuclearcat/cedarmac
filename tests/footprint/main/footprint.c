// SPDX-License-Identifier: MIT
// One stock AP sends to the same station application with each driver.
// Both boards forget the temporary network at reset. Print counts only.
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#ifdef CONFIG_CEDARMAC_FOOTPRINT_STICKC_QUIET
#include "../../../main/m5stickc.h"
#endif

enum { UP = 1, DOWN = 2, CHANNEL = CONFIG_CEDARMAC_FOOTPRINT_CHANNEL,
       PORT = 4501, DATAGRAM = 1200, MAX_PACKETS = 5000 };
static EventGroupHandle_t events;
static esp_netif_t *iface;
static uint8_t block[4 * 1440];
static const unsigned rates[] = {8, 16};

static void fail(unsigned line)
{
    printf("FOOT ERROR %u\n", line);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
}

#define CHECK(test) do { if (!(test)) fail(__LINE__); } while (0)

static void event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if ((base == WIFI_EVENT && id == WIFI_EVENT_AP_START) ||
        (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP &&
         ((const ip_event_got_ip_t *)data)->esp_netif == iface)) {
        xEventGroupSetBits(events, UP);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupSetBits(events, DOWN);
    }
}

static void wait_for(unsigned expected)
{
    EventBits_t bits = xEventGroupWaitBits(events, UP | DOWN, pdTRUE, pdFALSE, pdMS_TO_TICKS(20000));
    CHECK((bits & (UP | DOWN)) == expected);
}

static void timeout(int fd, unsigned ms)
{
    struct timeval t = {.tv_sec = ms / 1000, .tv_usec = ms % 1000 * 1000};
    CHECK(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t)) == 0);
    CHECK(setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t)) == 0);
}

static int listener(int kind)
{
    int fd = socket(AF_INET, kind, 0);
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(PORT)};
    CHECK(fd >= 0 && bind(fd, (struct sockaddr *)&local, sizeof(local)) == 0);
    return fd;
}

static unsigned packets(unsigned rate)
{
    return 3000000 / (DATAGRAM * 8 / rate);
}

#ifdef CONFIG_CEDARMAC_FOOTPRINT_AP

static void request(int fd, uint8_t code)
{
    uint8_t received;
    CHECK(recv(fd, &received, 1, 0) == 1 && received == code);
}

static void send_udp(int fd, unsigned rate)
{
    unsigned sent = 0;
    const unsigned step = DATAGRAM * 8 / rate;
    int64_t start = esp_timer_get_time(), next = start;
    for (unsigned i = 0; i < packets(rate); ++i) {
        int64_t now = esp_timer_get_time();
        if (next > now) {
            esp_rom_delay_us(next - now);
        } else if (now - next > 2 * step) {
            next = now; // Bound catch-up bursts if the sender stalls.
        }
        next += step;
        block[0] = rate;
        block[1] = i >> 8;
        block[2] = i;
        int n = send(fd, block, DATAGRAM, 0);
        CHECK(n == DATAGRAM || (n < 0 && (errno == ENOMEM || errno == ENOBUFS || errno == EAGAIN)));
        sent += n == DATAGRAM;
        CHECK(esp_timer_get_time() - start < 10000000);
    }
    unsigned elapsed = esp_timer_get_time() - start;
    printf("FOOT OFFER %u %u %u\n", rate, sent, elapsed < 3000000 ? 3000000 : elapsed);
    vTaskDelay(pdMS_TO_TICKS(50));
}

static void transfer(void)
{
    wait_for(UP);
    int server = listener(SOCK_STREAM);
    timeout(server, 30000);
    CHECK(listen(server, 1) == 0);
    puts("FOOT LISTEN");
    struct sockaddr_in peer;
    socklen_t len = sizeof(peer);
    int fd = accept(server, (struct sockaddr *)&peer, &len);
    CHECK(fd >= 0);
    timeout(fd, 6000);
    peer.sin_port = htons(PORT);
    int udp = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(udp >= 0 && connect(udp, (struct sockaddr *)&peer, sizeof(peer)) == 0);
    timeout(udp, 100);
    for (unsigned i = 0; i < sizeof(rates) / sizeof(*rates); ++i) {
        request(fd, rates[i]);
        send_udp(udp, rates[i]);
    }
    close(udp);
    request(fd, 'T');
    int64_t start = esp_timer_get_time();
    unsigned sent = 0;
    while (esp_timer_get_time() - start < 4000000) {
        int n = send(fd, block, sizeof(block), 0);
        CHECK(n > 0);
        sent += n;
    }
    close(fd);
    printf("FOOT STREAM %u\n", sent);
    fd = accept(server, NULL, NULL);
    CHECK(fd >= 0);
    timeout(fd, 3000);
    request(fd, 'R');
    CHECK(send(fd, "K", 1, 0) == 1);
    close(fd);
    close(server);
    vTaskDelay(pdMS_TO_TICKS(500));
}

#else

static void heap(const char *stage)
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    printf("FOOT HEAP %s %u %u %u\n", stage, (unsigned)info.total_free_bytes,
           (unsigned)info.minimum_free_bytes, (unsigned)info.largest_free_block);
}

static int join(void)
{
    CHECK(esp_wifi_connect() == ESP_OK);
    wait_for(UP);
    esp_netif_ip_info_t ip;
    wifi_ap_record_t ap;
    wifi_phy_mode_t mode;
    wifi_ps_type_t ps;
    CHECK(esp_netif_get_ip_info(iface, &ip) == ESP_OK && ip.ip.addr && ip.gw.addr);
    CHECK(esp_wifi_sta_get_ap_info(&ap) == ESP_OK && ap.authmode == WIFI_AUTH_WPA2_PSK &&
          ap.primary == CHANNEL);
    CHECK(esp_wifi_sta_get_negotiated_phymode(&mode) == ESP_OK && mode == WIFI_PHY_MODE_HT20);
    CHECK(esp_wifi_get_ps(&ps) == ESP_OK && ps == WIFI_PS_NONE);
    vTaskDelay(pdMS_TO_TICKS(500));
    printf("FOOT LINK %d\n", ap.rssi);
    heap("joined");
    struct sockaddr_in gateway = {.sin_family = AF_INET, .sin_port = htons(PORT),
                                  .sin_addr.s_addr = ip.gw.addr};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0);
    timeout(fd, 8000);
    CHECK(connect(fd, (struct sockaddr *)&gateway, sizeof(gateway)) == 0);
    return fd;
}

static void receive_udp(int control, int udp, uint8_t rate)
{
    uint8_t seen[(MAX_PACKETS + 7) / 8] = {0};
    unsigned received = 0, duplicates = 0, count = packets(rate);
    CHECK(count <= MAX_PACKETS && send(control, &rate, 1, 0) == 1);
    int64_t deadline = esp_timer_get_time() + 11000000;
    while (received < count) {
        int n = recv(udp, block, sizeof(block), 0);
        if (n < 0 && errno == EAGAIN) {
            break;
        }
        CHECK(n == DATAGRAM && block[0] == rate && esp_timer_get_time() < deadline);
        unsigned seq = block[1] * 256u + block[2];
        CHECK(seq < count);
        uint8_t bit = 1u << (seq % 8);
        if (seen[seq / 8] & bit) {
            ++duplicates;
        } else {
            seen[seq / 8] |= bit;
            ++received;
        }
    }
    CHECK(received);
    printf("FOOT UDP %u %u %u\n", rate, received, duplicates);
}

static void transfer(void)
{
    int fd = join();
    int udp = listener(SOCK_DGRAM);
    timeout(udp, 900);
    for (unsigned i = 0; i < sizeof(rates) / sizeof(*rates); ++i) {
        receive_udp(fd, udp, rates[i]);
    }
    close(udp);
    vTaskDelay(pdMS_TO_TICKS(200));
    unsigned received = 0;
    int64_t start = esp_timer_get_time(), last = start;
    CHECK(send(fd, "T", 1, 0) == 1);
    int n;
    while ((n = recv(fd, block, sizeof(block), 0)) > 0) {
        last = esp_timer_get_time();
        received += n;
    }
    CHECK(!n && received && last > start);
    printf("FOOT TCP %u %u\n", received, (unsigned)(last - start));
    close(fd);
    heap("traffic");
    CHECK(esp_wifi_disconnect() == ESP_OK);
    wait_for(DOWN);
    vTaskDelay(pdMS_TO_TICKS(500));
    fd = join();
    CHECK(send(fd, "R", 1, 0) == 1 && recv(fd, block, 1, 0) == 1 && block[0] == 'K');
    close(fd);
    CHECK(esp_wifi_disconnect() == ESP_OK);
    wait_for(DOWN);
}
#endif

static void configure(void)
{
    char line[41];
    size_t used = 0;
    while (used < sizeof(line)) {
        if (read(STDIN_FILENO, line + used, 1) == 1) {
            ++used;
        } else {
            vTaskDelay(1);
        }
    }
    CHECK(line[40] == '\n');
    line[40] = 0;
    CHECK(strspn(line, "0123456789abcdef") == 40);
    wifi_config_t cfg = {0};
#ifdef CONFIG_CEDARMAC_FOOTPRINT_AP
    wifi_interface_t role = WIFI_IF_AP;
    snprintf((char *)cfg.ap.ssid, sizeof(cfg.ap.ssid), "test-%.8s", line);
    memcpy(cfg.ap.password, line + 8, 32);
    cfg.ap.channel = CHANNEL;
    cfg.ap.max_connection = 1;
    cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
#else
    wifi_interface_t role = WIFI_IF_STA;
    snprintf((char *)cfg.sta.ssid, sizeof(cfg.sta.ssid), "test-%.8s", line);
    memcpy(cfg.sta.password, line + 8, 32);
    cfg.sta.channel = CHANNEL;
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
#endif
    CHECK(esp_wifi_set_protocol(role, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N) == ESP_OK);
    CHECK(esp_wifi_set_bandwidth(role, WIFI_BW20) == ESP_OK);
    CHECK(esp_wifi_set_config(role, &cfg) == ESP_OK);
#ifdef CONFIG_CEDARMAC_FOOTPRINT_AP
    CHECK(esp_wifi_config_11b_rate(role, true) == ESP_OK);
#endif
    for (size_t i = 0; i < sizeof(cfg); ++i) {
        ((volatile uint8_t *)&cfg)[i] = 0;
    }
    for (size_t i = 0; i < sizeof(line); ++i) {
        ((volatile char *)line)[i] = 0;
    }
}

void app_main(void)
{
#ifdef CONFIG_CEDARMAC_FOOTPRINT_STICKC_QUIET
    CHECK(stick_quiet(NULL) == ESP_OK);
#endif
    esp_log_level_set("*", ESP_LOG_NONE);
    CHECK(esp_netif_init() == ESP_OK && esp_event_loop_create_default() == ESP_OK);
    events = xEventGroupCreate();
#ifdef CONFIG_CEDARMAC_FOOTPRINT_AP
    iface = esp_netif_create_default_wifi_ap();
    printf("FOOT READY ap %u\n", CHANNEL);
#else
    iface = esp_netif_create_default_wifi_sta();
#ifdef CONFIG_CEDARMAC_STA_ONLY
    printf("FOOT READY station %u %u\n", CONFIG_CEDARMAC_RX_BUFFERS, CHANNEL);
#elif defined(CONFIG_CEDARMAC_IDF_API)
    printf("FOOT READY full %u\n", CHANNEL);
#else
    printf("FOOT READY stock %u\n", CHANNEL);
#endif
    heap("before");
#endif
    CHECK(iface && events);
    CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event, NULL) == ESP_OK);
    CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event, NULL) == ESP_OK);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    CHECK(esp_wifi_init(&init) == ESP_OK && esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK);
#ifdef CONFIG_CEDARMAC_FOOTPRINT_AP
    CHECK(esp_wifi_set_mode(WIFI_MODE_AP) == ESP_OK);
#else
    CHECK(esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK && esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK);
#endif
    configure();
    CHECK(esp_wifi_start() == ESP_OK);
#ifndef CONFIG_CEDARMAC_FOOTPRINT_AP
    heap("started");
#endif
    transfer();
    CHECK(esp_wifi_stop() == ESP_OK && esp_wifi_deinit() == ESP_OK);
    esp_netif_destroy_default_wifi(iface);
    puts("FOOT PASS");
}
