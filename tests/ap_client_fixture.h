// SPDX-License-Identifier: MIT
// Emulator only. Exercise the actual ESP-NETIF DHCP server via lwIP loopback.
#pragma once

#include "esp_netif.h"
#include "lwip/etharp.h"
#include "lwip/prot/dhcp.h"
#include "lwip/sockets.h"
#include <string.h>
#include <unistd.h>

static inline void request_test_lease(esp_netif_t *ap, uint8_t subnet, const uint8_t mac[6])
{
    esp_netif_ip_info_t local;
    ESP_ERROR_CHECK(esp_netif_get_ip_info(ap, &local));
    ESP_ERROR_CHECK(local.ip.addr == ESP_IP4TOADDR(192, 168, subnet, 1) ? ESP_OK : ESP_FAIL);
    struct dhcp_msg request = {
        .op = DHCP_BOOTREQUEST, .htype = 1, .hlen = 6, .xid = htonl(42),
        // The synthetic client has no radio association to receive unicast.
        .flags = htons(0x8000), .cookie = htonl(DHCP_MAGIC_COOKIE),
        .options = {DHCP_OPTION_MESSAGE_TYPE, 1, DHCP_REQUEST,
                    DHCP_OPTION_REQUESTED_IP, 4, 192, 168, subnet, 2, DHCP_OPTION_END},
    };
    memcpy(request.chaddr, mac, 6);
    struct sockaddr_in server = {.sin_family = AF_INET, .sin_port = htons(67),
                                 .sin_addr.s_addr = local.ip.addr};
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    ESP_ERROR_CHECK(fd >= 0 ? ESP_OK : ESP_FAIL);
    int sent = sendto(fd, &request, sizeof(request), 0, (struct sockaddr *)&server, sizeof(server));
    close(fd);
    ESP_ERROR_CHECK(sent == sizeof(request) ? ESP_OK : ESP_FAIL);
}

static inline esp_err_t add_test_arp(void *arg)
{
    esp_netif_pair_mac_ip_t *pair = arg;
    ip4_addr_t ip = {.addr = pair->ip.addr};
    struct eth_addr mac;
    memcpy(mac.addr, pair->mac, sizeof(mac.addr));
    return etharp_add_static_entry(&ip, &mac) == ERR_OK ? ESP_OK : ESP_FAIL;
}

static inline void cache_test_address(esp_netif_t *ap, const uint8_t mac[6], uint32_t address)
{
    esp_netif_pair_mac_ip_t pair = {.ip.addr = address};
    memcpy(pair.mac, mac, sizeof(pair.mac));
    ESP_ERROR_CHECK(esp_netif_tcpip_exec(add_test_arp, &pair));
    pair.ip.addr = 0;
    ESP_ERROR_CHECK(esp_netif_arp_get_client_by_mac(ap, &pair));
    ESP_ERROR_CHECK(pair.ip.addr == address ? ESP_OK : ESP_FAIL);
}
