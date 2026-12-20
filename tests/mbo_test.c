// SPDX-License-Identifier: MIT
#include "mbo.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void channels(void)
{
    cedarmac_mbo_channels_t list = {0};
    assert(!mbo_add(&list, 81, 0, 0, 1));
    assert(!mbo_add(&list, 81, 14, 0, 1));
    assert(!mbo_add(&list, 82, 1, 0, 1));
    assert(!mbo_add(&list, 81, 1, 2, 1));
    assert(!mbo_add(&list, 81, 1, 1, 4));
    assert(mbo_add(&list, 81, 11, 1, 2));
    assert(mbo_add(&list, 81, 6, 0, 3));
    assert(mbo_add(&list, 81, 1, 1, 2));
    assert(!mbo_add(&list, 81, 11, 0, 2));

    uint8_t ie[MBO_ASSOC_MAX], body[MBO_UPDATE_MAX];
    assert(mbo_station(ie, NULL) == MBO_PROBE_LEN);
    assert(!memcmp(ie, (uint8_t[]){221, 7, 0x50, 0x6f, 0x9a, 22, 3, 1, 3}, 9));
    size_t n = mbo_station(ie, &list);
    assert(n == 22 && !memcmp(ie + 6, (uint8_t[]){
        2, 5, 81, 1, 11, 1, 2, 2, 4, 81, 6, 0, 3, 3, 1, 3}, 16));
    cedarmac_mbo_peer_t peer = {0};
    assert(mbo_association(&peer, ie));
    assert(peer.cellular == 3 && !peer.token && !memcmp(&peer.channels, &list, sizeof(list)));

    n = mbo_notify(body, &(cedarmac_mbo_channels_t){0}, 1);
    assert(n == 10 && !memcmp(body, (uint8_t[]){10, 26, 1, 221, 221, 4, 0x50, 0x6f, 0x9a, 2}, 10));
    assert(mbo_update(&peer, body, n) && !peer.channels.reported && peer.token == 1);
    n = mbo_notify(body, &list, 2);
    assert(n == 25 && !memcmp(body + 4, (uint8_t[]){
        221, 9, 0x50, 0x6f, 0x9a, 2, 81, 1, 11, 1, 2,
        221, 8, 0x50, 0x6f, 0x9a, 2, 81, 6, 0, 3}, 21));
    assert(!mbo_update(&peer, body, n - 1) && !peer.channels.reported && peer.token == 1);
    assert(mbo_update(&peer, body, n) && !memcmp(&peer.channels, &list, sizeof(list)));
    assert(peer.token == 2);
    list = (cedarmac_mbo_channels_t){0};
    for (unsigned ch = 1; ch <= MBO_CHANNEL_MAX; ++ch) {
        assert(mbo_add(&list, 81, ch, (uint8_t[]){1, 0, 255}[ch % 3], (ch / 3) % 4));
    }
    assert(mbo_station(ie, &list) <= sizeof(ie));
    assert(mbo_association(&peer, ie) && peer.channels.reported == 0x3ffe);
    n = mbo_notify(body, &list, 255);
    assert(n <= sizeof(body) && mbo_update(&peer, body, n));
    assert(peer.token == 255 && !memcmp(&peer.channels, &list, sizeof(list)));
    puts("PASS  MBO probe, grouped association preferences, WNM replacement and clearing for channels 1-13");
}

static void offers(void)
{
    uint8_t ie[MBO_AP_LEN];
    mbo_offer_t o;
    assert(!mbo_ap(ie, CEDARMAC_MBO_DISABLED));
    assert(mbo_ap(ie, CEDARMAC_MBO_ACCEPT) == 9 && mbo_offer(&o, ie));
    assert(o.present && !o.disallowed && !o.retry);
    assert(mbo_ap(ie, CEDARMAC_MBO_DISALLOW_FULL) == 12 && mbo_offer(&o, ie));
    assert(o.present && o.disallowed && ie[11] == 2);
    assert(mbo_transition(ie, false) == 9 && ie[6] == 6 && mbo_offer(&o, ie));
    assert(mbo_transition(ie, true) == 9 && ie[6] == 7 && mbo_offer(&o, ie));
    uint8_t delay[] = {221, 11, 0x50, 0x6f, 0x9a, 22, 6, 1, 4, 8, 2, 4, 1};
    assert(mbo_offer(&o, delay) && o.retry && o.delay == 260 && !o.present);
    --delay[1];
    assert(!mbo_offer(&o, delay));
    puts("PASS  MBO AP admission policy, transition reason, rejection and retry delay");
}

int main(void)
{
    channels();
    offers();
}
