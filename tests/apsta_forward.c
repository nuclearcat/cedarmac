// SPDX-License-Identifier: MIT
// QEMU. Exercise the real CedarMAC queues, ESP-NETIF and lwIP without starting the radio.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_wifi.h"
#include "freertos/semphr.h"
#include "lwip/inet_chksum.h"
#include "lwip/prot/etharp.h"
#include "lwip/prot/ip.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/udp.h"
#include "lwip/tcpip.h"
#include "../components/cedarmac/net_port.h"

#define CHECK(expr) ESP_ERROR_CHECK((expr) ? ESP_OK : ESP_FAIL)

typedef struct {
    net_port_t *port;
    struct eth_addr mac, peer;
    uint32_t address, remote;
} endpoint_t;

typedef struct {
    struct eth_hdr eth;
    struct ip_hdr ip;
    struct udp_hdr udp;
    uint8_t data[4];
} datagram_t;

static void sync_input(void *arg)
{
    xSemaphoreGive((SemaphoreHandle_t)arg);
}

static void input(net_port_t *port, void *frame, size_t len)
{
    // Wait for the TCP/IP thread to consume the frame even when no TX is expected.
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    CHECK(done && net_port_input(port, frame, len));
    CHECK(tcpip_callback(sync_input, done) == ERR_OK);
    CHECK(xSemaphoreTake(done, pdMS_TO_TICKS(1000)) == pdTRUE);
    vSemaphoreDelete(done);
}

static void learn(endpoint_t *side, uint32_t neighbor)
{
    esp_netif_ip_info_t info;
    ESP_ERROR_CHECK(esp_netif_get_ip_info(side->port->iface, &info));
    ESP_ERROR_CHECK(esp_netif_get_mac(side->port->iface, side->mac.addr));
    side->address = info.ip.addr;
    struct arp_frame {
        struct eth_hdr eth;
        struct etharp_hdr arp;
    } *frame = calloc(1, sizeof(*frame));
    CHECK(frame);
    frame->eth = (struct eth_hdr){.src = side->peer, .dest = side->mac, .type = PP_HTONS(ETHTYPE_ARP)};
    frame->arp = (struct etharp_hdr){
        .hwtype = PP_HTONS(1), .proto = PP_HTONS(ETHTYPE_IP), .hwlen = 6, .protolen = 4,
        .opcode = PP_HTONS(ARP_REQUEST), .shwaddr = side->peer,
    };
    memcpy(&frame->arp.sipaddr, &neighbor, 4);
    memcpy(&frame->arp.dipaddr, &side->address, 4);
    net_port_flush(side->port);
    input(side->port, frame, sizeof(*frame));
    net_packet_t *reply = net_port_take(side->port);
    CHECK(reply && reply->length == sizeof(*frame));
    CHECK(((struct arp_frame *)reply->bytes)->arp.opcode == PP_HTONS(ARP_REPLY));
    free(reply);
}

static void send_udp(endpoint_t *from, uint32_t dst, uint16_t sport, uint16_t dport)
{
    datagram_t *frame = calloc(1, sizeof(*frame));
    CHECK(frame);
    frame->eth = (struct eth_hdr){.src = from->peer, .dest = from->mac, .type = PP_HTONS(ETHTYPE_IP)};
    IPH_VHL_SET(&frame->ip, 4, 5);
    IPH_LEN_SET(&frame->ip, PP_HTONS(sizeof(*frame) - sizeof(frame->eth)));
    IPH_TTL_SET(&frame->ip, 64);
    IPH_PROTO_SET(&frame->ip, IP_PROTO_UDP);
    frame->ip.src.addr = from->remote;
    frame->ip.dest.addr = dst;
    IPH_CHKSUM_SET(&frame->ip, inet_chksum(&frame->ip, sizeof(frame->ip)));
    frame->udp.src = sport;
    frame->udp.dest = dport;
    frame->udp.len = PP_HTONS(sizeof(frame->udp) + sizeof(frame->data));
    memcpy(frame->data, "test", 4);
    input(from->port, frame, sizeof(*frame));
}

static uint16_t receive_udp(endpoint_t *to, uint32_t src, uint16_t dport)
{
    net_packet_t *packet = net_port_take(to->port);
    CHECK(packet && packet->length == sizeof(datagram_t));
    const datagram_t *frame = (const datagram_t *)packet->bytes;
    CHECK(eth_addr_eq(&frame->eth.dest, &to->peer) && eth_addr_eq(&frame->eth.src, &to->mac));
    CHECK(frame->eth.type == PP_HTONS(ETHTYPE_IP) && IPH_PROTO(&frame->ip) == IP_PROTO_UDP);
    CHECK(frame->ip.src.addr == src && frame->ip.dest.addr == to->remote);
    CHECK(IPH_TTL(&frame->ip) == 63 && !inet_chksum(&frame->ip, sizeof(frame->ip)));
    CHECK(frame->udp.dest == dport && !memcmp(frame->data, "test", 4));
    uint16_t sport = frame->udp.src;
    free(packet);
    return sport;
}

static void exchange(endpoint_t *client, endpoint_t *server, bool nat)
{
    const uint16_t sport = PP_HTONS(4200), dport = PP_HTONS(5300);
    send_udp(client, server->remote, sport, dport);
    if (IP_FORWARD) {
        uint32_t src = nat ? server->address : client->remote;
        uint16_t mapped = receive_udp(server, src, dport);
        CHECK(nat ? mapped != 0 : mapped == sport);
        send_udp(server, src, dport, mapped);
        CHECK(receive_udp(client, server->remote, sport) == dport);
    } else {
        send_udp(server, client->remote, dport, sport);
    }
    CHECK(!net_port_pending(client->port) && !net_port_pending(server->port));
    CHECK(!client->port->drops && !server->port->drops);
    printf("APSTA PASS forwarding=%d napt=%d\n", IP_FORWARD, nat);
}

#ifdef CONFIG_CEDARMAC_STA_WMM
static void shared_slots(net_port_t *port)
{
    wmm_edca_t edca[WMM_AC_COUNT] = {{7, 4, 10}, {3, 4, 10}, {2, 3, 4}, {2, 2, 3}};
    uint8_t packet[34] = {[12] = 8, [14] = 0x45};
    for (unsigned round = 0; round < 3; ++round) {
        for (unsigned i = 0; i < NET_PORT_STA_DEPTH; ++i) {
            packet[0] = i;
            packet[15] = (i & 7) << 5;
            ESP_ERROR_CHECK(net_port_send(port, packet, sizeof(packet)));
        }
        // Staging all entries in the scheduler must not release any
        // capacity. The worker can never block waiting for itself.
        CHECK(!net_port_take_data(port, edca, 0));
        CHECK(net_port_depth(port) == NET_PORT_STA_DEPTH);
        CHECK(net_port_send(port, packet, sizeof(packet)) == ESP_ERR_NO_MEM);
        CHECK(port->drops == round + 1 && !port->waits);
        net_packet_t *voice = net_port_take_data(port, edca, -1);
        CHECK(voice && voice->bytes[0] == 6);
        free(voice);
        ESP_ERROR_CHECK(net_port_send(port, packet, sizeof(packet)));
        CHECK(net_port_depth(port) == NET_PORT_STA_DEPTH);
        net_port_flush(port);
        CHECK(!net_port_pending(port));
    }
    puts("APSTA PASS shared WMM capacity, nonblocking worker, flush and reuse");
}
#endif

void app_main(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    CHECK(esp_wifi_start() == ESP_ERR_WIFI_NOT_INIT);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    esp_netif_t *ap = esp_netif_create_default_wifi_ap();
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    CHECK(ap && sta);
    endpoint_t client = {.port = idf_ap_port(), .peer = {{2, 0, 0, 0, 0, 1}},
                         .remote = ESP_IP4TOADDR(192, 168, 4, 2)};
    endpoint_t server = {.port = idf_sta_port(), .peer = {{2, 0, 0, 0, 0, 2}},
                         .remote = ESP_IP4TOADDR(198, 51, 100, 7)};
    client.port->worker = server.port->worker = xTaskGetCurrentTaskHandle();
    esp_netif_ip_info_t ip = {.ip.addr = ESP_IP4TOADDR(192, 0, 2, 2),
                              .netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0),
                              .gw.addr = ESP_IP4TOADDR(192, 0, 2, 1)};
    ESP_ERROR_CHECK(esp_netif_dhcpc_stop(sta));
    ESP_ERROR_CHECK(esp_netif_set_ip_info(sta, &ip));
    esp_netif_action_start(ap, NULL, 0, NULL);
    esp_netif_action_start(sta, NULL, 0, NULL);
    esp_netif_action_connected(sta, NULL, 0, NULL);
    ESP_ERROR_CHECK(esp_netif_set_default_netif(sta));
    // The server is outside both subnets. Only its gateway answers ARP.
    learn(&client, client.remote);
    learn(&server, ip.gw.addr);
    exchange(&client, &server, false);
    if (IP_NAPT) {
        ESP_ERROR_CHECK(esp_netif_napt_enable(ap));
        exchange(&client, &server, true);
        ESP_ERROR_CHECK(esp_netif_napt_disable(ap));
        exchange(&client, &server, false);
    }
#ifdef CONFIG_CEDARMAC_STA_WMM
    shared_slots(server.port);
#endif
    esp_netif_action_disconnected(sta, NULL, 0, NULL);
    esp_netif_action_stop(sta, NULL, 0, NULL);
    esp_netif_action_stop(ap, NULL, 0, NULL);
    client.port->worker = server.port->worker = NULL;
    esp_netif_destroy_default_wifi(sta);
    esp_netif_destroy_default_wifi(ap);
    ESP_ERROR_CHECK(esp_wifi_deinit());
    puts("APSTA test complete");
}
