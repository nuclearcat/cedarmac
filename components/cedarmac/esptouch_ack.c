// SPDX-License-Identifier: MIT
#include "esptouch_ack.h"
#include "sdkconfig.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"
#include "lwip/udp.h"
#include <stdatomic.h>
#include <string.h>

enum { IDLE, QUEUED, SENT, CANCELLED };
static atomic_int state;
static sc_ack_t request;

// lwIP can prepend protocol headers in place. Give each destination a
// fresh transport buffer so the second datagram is still exactly one ACK.
static bool transmit(struct udp_pcb *pcb, struct netif *sta, const ip_addr_t *addr,
                     u16_t port, const uint8_t *data, u16_t size)
{
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, size, PBUF_RAM);
    if (!p) {
        return false;
    }
    bool sent = pbuf_take(p, data, size) == ERR_OK &&
                udp_sendto_if(pcb, p, addr, port, sta) == ERR_OK;
    pbuf_free(p);
    return sent;
}

// Only acknowledge on the newly associated station, even when another
// interface owns the default route. No raw lwIP API runs on the radio task.
static bool send_ack(struct netif *sta)
{
    uint8_t data[11] = {request.token};
    bool v1 = request.type == SC_TYPE_ESPTOUCH;
    unsigned size = v1 ? 11 : 7;
    u16_t port = 18266 + (request.type == SC_TYPE_ESPTOUCH_V2 ? request.token * 10000 : 0);
#ifdef CONFIG_CEDARMAC_AIRKISS
    if (request.type == SC_TYPE_AIRKISS) {
        port = 10000;
    }
#endif
    memcpy(data + 1, request.mac, 6);
    memcpy(data + 7, &netif_ip4_addr(sta)->addr, 4);
    struct udp_pcb *pcb = udp_new();
    if (!pcb) {
        return false;
    }
    bool sent = false;
    ip_addr_t peer;
    IP_ADDR4(&peer, request.phone[0], request.phone[1], request.phone[2], request.phone[3]);
    if (request.type != SC_TYPE_ESPTOUCH_V2 &&
        ip4_addr_netcmp(ip_2_ip4(&peer), netif_ip4_addr(sta), netif_ip4_netmask(sta)) &&
        !ip4_addr_cmp(ip_2_ip4(&peer), netif_ip4_addr(sta)) &&
        !ip4_addr_isany(ip_2_ip4(&peer)) && !ip4_addr_ismulticast(ip_2_ip4(&peer)) &&
        !ip4_addr_isbroadcast(ip_2_ip4(&peer), sta)) {
        sent = transmit(pcb, sta, &peer, port, data, size);
    }
    ip_set_option(pcb, SOF_BROADCAST);
    IP_ADDR4(&peer, 255, 255, 255, 255);
    sent |= transmit(pcb, sta, &peer, port, data, size);
    udp_remove(pcb);
    return sent;
}

static void on_tcpip(void *arg)
{
    (void)arg;
    bool sent = false;
    if (atomic_load(&state) == QUEUED) {
        struct netif *sta;
        NETIF_FOREACH(sta) {
            if (netif_is_up(sta) && netif_is_link_up(sta) && !ip4_addr_isany_val(*netif_ip4_addr(sta)) &&
                sta->hwaddr_len == 6 && !memcmp(sta->hwaddr, request.mac, 6)) {
                sent = send_ack(sta);
                break;
            }
        }
    }
    int expected = QUEUED;
    if (!atomic_compare_exchange_strong(&state, &expected, sent ? SENT : IDLE)) {
        atomic_store(&state, IDLE);
    }
}

void sc_ack_cancel(void)
{
    // A callback in flight owns request until it sees the cancellation.
    int expected = QUEUED;
    if (!atomic_compare_exchange_strong(&state, &expected, CANCELLED) && expected == SENT) {
        atomic_store(&state, IDLE);
    }
}

bool sc_ack_poll(const sc_ack_t *ack)
{
    switch (atomic_load(&state)) {
    case SENT:
        atomic_store(&state, IDLE);
        return true;
    case IDLE:
        request = *ack;
        atomic_store(&state, QUEUED);
        if (tcpip_try_callback(on_tcpip, NULL) != ERR_OK) {
            atomic_store(&state, IDLE);
        }
        break;
    }
    return false;
}
