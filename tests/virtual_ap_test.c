// SPDX-License-Identifier: MIT
#include "virtual_ap.h"
#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void addresses(uint8_t *packet, uint32_t src, uint32_t dst)
{
    bool arp = packet[13] == 6;
    memcpy(packet + (arp ? 28 : 26), &src, 4);
    memcpy(packet + (arp ? 38 : 30), &dst, 4);
}

int main(void)
{
    uint8_t packet[64] = {[12] = 8, [14] = 0x45};
    const uint32_t primary = inet_addr("192.168.4.1"), second = inet_addr("192.168.5.1");
    const uint32_t mask = inet_addr("255.255.255.0"), client = inet_addr("192.168.5.2");
    const uint32_t bcast = inet_addr("192.168.5.255");
    addresses(packet, client, second);
    for (size_t len = 0; len < 34; ++len) {
        assert(!virtual_ap_local(packet, len, second, mask, true));
    }
    assert(virtual_ap_local(packet, 34, second, mask, true));
    assert(!virtual_ap_local(packet, 34, primary, mask, true));
    assert(!virtual_ap_local(packet, 34, second, mask, false));
    addresses(packet, second, client);
    assert(virtual_ap_local(packet, 34, second, mask, false));
    addresses(packet, client, primary);
    assert(!virtual_ap_local(packet, 34, second, mask, true));
    assert(!virtual_ap_local(packet, 34, primary, mask, true));
    addresses(packet, second, primary);
    assert(!virtual_ap_local(packet, 34, second, mask, false));
    addresses(packet, client, inet_addr("192.168.5.3"));
    assert(!virtual_ap_local(packet, 34, second, mask, true));
    addresses(packet, 0, UINT32_MAX);
    assert(virtual_ap_local(packet, 34, second, mask, true)); // DHCP discovery.
    addresses(packet, second, bcast);
    assert(virtual_ap_local(packet, 34, second, mask, false));
    assert(!virtual_ap_local(packet, 34, primary, mask, false));
    addresses(packet, client, inet_addr("239.255.4.13"));
    assert(virtual_ap_local(packet, 34, second, mask, true));
    packet[14] = 0x46;
    assert(!virtual_ap_local(packet, 34, second, mask, true));
    packet[13] = 6;
    memcpy(packet + 22, packet + 6, 6);
    memcpy(packet + 14, (uint8_t[]){0, 1, 8, 0, 6, 4, 0, 1}, 8);
    addresses(packet, 0, client);
    assert(!virtual_ap_local(packet, 41, second, mask, true));
    assert(virtual_ap_local(packet, 42, second, mask, true)); // Address probe.
    assert(!virtual_ap_local(packet, 42, primary, mask, true));
    addresses(packet, client, second);
    assert(virtual_ap_local(packet, 42, second, mask, true));
    addresses(packet, client, primary);
    assert(!virtual_ap_local(packet, 42, second, mask, true));
    addresses(packet, second, client);
    assert(virtual_ap_local(packet, 42, second, mask, false));
    packet[22]++;
    assert(!virtual_ap_local(packet, 42, second, mask, false));
    puts("PASS  Virtual AP restricts local IPv4 and ARP to each subnet, including DHCP and group delivery");
}
