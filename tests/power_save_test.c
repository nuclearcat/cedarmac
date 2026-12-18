// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "power_save.h"

static const sta_tim_t dtim = {.interval_tu = 100, .period = 2};
static const int64_t t = INT64_C(1) << 36; // Beyond the 32-bit clock wrap.
static int64_t wake;

static power_save_t begin(void)
{
    power_save_t p = {0};
    assert(ps_poll(&p, t, &wake) == PS_WAIT && !wake);
    ps_beacon(&p, dtim, STA_DEFAULT_LISTEN_INTERVAL, t);
    ps_activity(&p, t);
    assert(ps_poll(&p, t + 49999, &wake) == PS_WAIT);
    assert(ps_poll(&p, t + 50000, &wake) == PS_SEND_SLEEP && !wake);
    assert(ps_poll(&p, t + 50500, &wake) == PS_WAIT && !wake);
    return p;
}

static power_save_t buffered(void)
{
    power_save_t p = begin();
    ps_complete(&p, true, t + 51000);
    assert(p.mode == PS_BUFFERED);
    assert(ps_poll(&p, t + 51000, &wake) == PS_DOZE && wake == t + 195800);
    assert(ps_poll(&p, t + 195800, &wake) == PS_WAIT && !wake);
    return p;
}

static void schedules(void)
{
    power_save_t p = buffered();
    int64_t at = t + 204800;
    sta_tim_t tim = dtim;
    tim.group = true;
    ps_beacon(&p, tim, STA_DEFAULT_LISTEN_INTERVAL, at);
    assert(ps_poll(&p, at + 14000, &wake) == PS_WAIT);
    ps_group(&p, at + 14000);
    assert(ps_poll(&p, at + 28999, &wake) == PS_WAIT);
    assert(ps_poll(&p, at + 29000, &wake) == PS_DOZE && wake == at + 195800);
    at += 204800;
    tim.group = false;
    tim.count = 1;
    ps_beacon(&p, tim, STA_DEFAULT_LISTEN_INTERVAL, at);
    assert(ps_poll(&p, at, &wake) == PS_DOZE && wake == at + 93400);
    at += 102400;
    tim.count = 0;
    tim.period = 255;
    ps_beacon(&p, tim, STA_DEFAULT_LISTEN_INTERVAL, at);
    assert(ps_poll(&p, at, &wake) == PS_DOZE && wake == at + 503000);
    at += 512000;
    tim.interval_tu = 25;
    ps_beacon(&p, tim, STA_DEFAULT_LISTEN_INTERVAL, at);
    assert(ps_poll(&p, at, &wake) == PS_DOZE && wake == at + 247000);
    at += 256000;
    ps_beacon(&p, dtim, 1, at);
    assert(ps_poll(&p, at, &wake) == PS_DOZE && wake == at + 93400);
    at += 102400;
    ps_beacon(&p, dtim, UINT16_MAX, at);
    assert(ps_poll(&p, at, &wake) == PS_DOZE && wake == at + 195800);
    ps_beacon(&p, dtim, 0, at + 204800);
    assert(ps_poll(&p, at + 204800, &wake) == PS_SEND_WAKE && !wake);
    puts("PASS  DTIM scheduling, group hold, one sleep per TIM and listen interval limits");

    p = buffered();
    at = t + 204800;
    for (unsigned i = 0; i < 50; ++i) {
        ps_beacon(&p, dtim, STA_DEFAULT_LISTEN_INTERVAL, at);
        if (i < 49) {
            assert(ps_poll(&p, at, &wake) == PS_DOZE);
        } else {
            assert(ps_poll(&p, at, &wake) == PS_SEND_WAKE);
        }
        at += 204800;
    }
    puts("PASS  Long idle associations periodically return to active mode");
}

static void traffic(void)
{
    power_save_t p = buffered();
    int64_t at = t + 204800;
    sta_tim_t tim = dtim;
    tim.unicast = tim.group = true;
    ps_beacon(&p, tim, STA_DEFAULT_LISTEN_INTERVAL, at);
    assert(p.buffered == 1 && ps_poll(&p, at, &wake) == PS_SEND_WAKE && !wake);
    assert(ps_poll(&p, at + 500, &wake) == PS_WAIT);
    ps_complete(&p, true, at + 1000);
    assert(p.mode == PS_ACTIVE && ps_poll(&p, at + 50000, &wake) == PS_WAIT);
    assert(ps_poll(&p, at + 51000, &wake) == PS_SEND_SLEEP);

    p = begin();
    ps_activity(&p, t + 50100); // TX enqueued before PM=1 confirmation
    ps_complete(&p, true, t + 51000);
    assert(ps_poll(&p, t + 51000, &wake) == PS_SEND_WAKE);
    p = buffered();
    ps_activity(&p, t + 65000); // Early wake for local TX
    assert(ps_poll(&p, t + 65000, &wake) == PS_SEND_WAKE);
    puts("PASS  Buffered unicast and local TX wake the AP even during a PM transition");
}

static void failures(void)
{
    power_save_t p = begin();
    ps_complete(&p, false, t + 51000);
    assert(p.failures == 1 && ps_poll(&p, t + 51000, &wake) == PS_SEND_WAKE);
    ps_complete(&p, false, t + 52000);
    assert(ps_poll(&p, t + 53000, &wake) == PS_WAIT && !wake);
    ps_beacon(&p, dtim, STA_DEFAULT_LISTEN_INTERVAL, t + 204800);
    assert(ps_poll(&p, t + 204800, &wake) == PS_WAIT && !wake);
    assert(ps_poll(&p, t + 1052000, &wake) == PS_SEND_WAKE && p.failures == 2);
    ps_complete(&p, true, t + 1053000);
    assert(p.mode == PS_ACTIVE && !p.wake_requested);
    p = buffered();
    assert(ps_poll(&p, t + 228799, &wake) == PS_WAIT);
    assert(ps_poll(&p, t + 228800, &wake) == PS_SEND_WAKE && p.missed == 1);
    ps_complete(&p, true, t + 229000);
    assert(ps_poll(&p, t + 500000, &wake) == PS_WAIT && !wake);
    p = buffered();
    ps_beacon(&p, (sta_tim_t){0}, STA_DEFAULT_LISTEN_INTERVAL, t + 204800);
    assert(ps_poll(&p, t + 204800, &wake) == PS_SEND_WAKE);
    p = begin();
    ps_complete(&p, true, t + 194000); // Too late for a useful nap
    assert(ps_poll(&p, t + 194000, &wake) == PS_WAIT && !wake);
    p = (power_save_t){0}; // Disconnect while PM=1 is outstanding
    ps_complete(&p, true, t + 195000);
    assert(p.mode == PS_ACTIVE && ps_poll(&p, t + 195000, &wake) == PS_WAIT);
    puts("PASS  Failed PM acknowledgements, missed beacons, stale completions and late entry");
}

int main(void)
{
    schedules();
    traffic();
    failures();
}
