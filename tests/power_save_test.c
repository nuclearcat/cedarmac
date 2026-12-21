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

static void maximum(void)
{
    power_save_t p = {0};
    ps_set_maximum(&p, true, t);
    ps_beacon(&p, dtim, 10, t);
    assert(ps_poll(&p, t + 50000, &wake) == PS_SEND_SLEEP);
    assert(ps_poll(&p, t + 50500, &wake) == PS_WAIT && !wake);
    ps_complete(&p, true, t + 51000);
    // A 100 TU, DTIM 2 AP. Skip intermediate DTIMs in maximum mode.
    assert(ps_poll(&p, t + 51000, &wake) == PS_DOZE && wake == t + 1015000);
    assert(ps_poll(&p, t + 204800 + 24000, &wake) == PS_WAIT && !p.missed);
    int64_t at = t + 1024000;
    sta_tim_t tim = dtim;
    tim.count = 1;
    ps_beacon(&p, tim, 3, at);
    ps_set_maximum(&p, true, at); // A repeated request preserves the alarm.
    assert(ps_poll(&p, at, &wake) == PS_DOZE && wake == at + 298200);
    at += 307200;
    tim = dtim;
    tim.group = true;
    ps_beacon(&p, tim, 1, at);
    assert(ps_poll(&p, at + 14999, &wake) == PS_WAIT);
    assert(ps_poll(&p, at + 15000, &wake) == PS_DOZE && wake == at + 93400);
    at += 102400;
    tim.unicast = true;
    ps_beacon(&p, tim, 10, at);
    assert(p.buffered == 1 && ps_poll(&p, at, &wake) == PS_SEND_WAKE);
    puts("PASS  Maximum modem sleep follows shorter and longer listen intervals and handles buffered traffic");
}

static void bounds(void)
{
    power_save_t p = {.mode = PS_BUFFERED, .maximum = true, .keepalive_at = t + 10000000};
    ps_beacon(&p, dtim, UINT16_MAX, t);
    // 48 whole beacons fit in half of the 10 s link timeout.
    assert(ps_poll(&p, t, &wake) == PS_DOZE && wake == t + 48 * 102400 - 9000);
    int64_t at = t + 48 * 102400;
    sta_tim_t tim = {.interval_tu = 4096, .period = 2};
    ps_beacon(&p, tim, UINT16_MAX, at); // Multiplication before clamping would overflow.
    assert(ps_poll(&p, at, &wake) == PS_DOZE && wake == at + 4194304 - 9000);
    at += 4194304;
    ps_beacon(&p, dtim, 10, at);
    assert(ps_poll(&p, at, &wake) == PS_DOZE && wake == p.keepalive_at);
    assert(ps_poll(&p, wake, &wake) == PS_SEND_WAKE);

    const sta_tim_t invalid[] = {
        {.interval_tu = 100}, {.interval_tu = 100, .period = 2, .count = 2},
        {.period = 1}, {.interval_tu = UINT16_MAX, .period = 1},
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        p = (power_save_t){.mode = PS_BUFFERED, .maximum = true, .keepalive_at = t + 10000000};
        ps_beacon(&p, dtim, 10, t);
        ps_beacon(&p, invalid[i], 10, t + 1);
        assert(!p.wake_at && !p.beacon_deadline && ps_poll(&p, t + 1, &wake) == PS_SEND_WAKE);
    }
    p = (power_save_t){.mode = PS_BUFFERED, .maximum = true, .keepalive_at = t + 10000000};
    ps_beacon(&p, dtim, 10, t);
    assert(ps_poll(&p, t, &wake) == PS_DOZE);
    assert(ps_poll(&p, t + 1047999, &wake) == PS_WAIT && !p.missed);
    assert(ps_poll(&p, t + 1048000, &wake) == PS_SEND_WAKE && p.missed == 1);
    puts("PASS  Long sleeps respect beacon boundaries, link timeout, keepalive and missed beacon recovery");
}

static void all_intervals(void)
{
    // Compute in 64-bit microseconds independently of the driver's
    // beacon-count arithmetic. Include periods on either side of both caps.
    const uint16_t periods[] = {1, 10, 16, 25, 99, 100, 499, 500, 501, 1000, 2000,
                                4096, 4882, 4883, UINT16_MAX};
    for (unsigned maximum = 0; maximum <= 1; ++maximum) {
        int64_t limit = maximum ? 5000000 : 512000;
        for (unsigned i = 0; i < sizeof(periods) / sizeof(periods[0]); ++i) {
            int64_t period = periods[i] * 1024;
            for (unsigned n = 1; n <= UINT16_MAX; ++n) {
                power_save_t p = {.mode = PS_BUFFERED, .maximum = maximum, .keepalive_at = t + 10000000};
                sta_tim_t tim = {.interval_tu = periods[i], .period = 251, .count = n % 251};
                int64_t delay = period * n;
                int64_t delivery = period * (tim.count ? tim.count : tim.period);
                if (!maximum && delay > delivery) {
                    delay = delivery;
                }
                if (delay > limit) {
                    delay = limit - limit % period;
                }
                ps_beacon(&p, tim, n, t);
                ps_action_t action = ps_poll(&p, t, &wake);
                if (!delay) {
                    assert(action == PS_SEND_WAKE && !wake);
                } else if (delay < 9000 + 5000) {
                    assert(action == PS_WAIT && !wake);
                } else {
                    assert(action == PS_DOZE && wake == t + delay - 9000);
                    assert(ps_poll(&p, t + 1, &wake) == PS_WAIT && !wake);
                }
            }
        }
    }
    puts("PASS  All 65535 listen intervals in both policies across 15 beacon periods");
}

static void policy_changes(void)
{
    power_save_t p = begin();
    ps_set_maximum(&p, true, t + 50500); // PM=1 still awaiting confirmation
    ps_complete(&p, true, t + 51000);
    assert(ps_poll(&p, t + 51000, &wake) == PS_SEND_WAKE);
    ps_complete(&p, true, t + 52000);
    assert(ps_poll(&p, t + 105000, &wake) == PS_WAIT && !p.wake_at);
    int64_t at = t + 204800;
    ps_beacon(&p, dtim, 10, at);
    assert(ps_poll(&p, at, &wake) == PS_SEND_SLEEP);
    ps_complete(&p, true, at + 1000);
    assert(ps_poll(&p, at + 1000, &wake) == PS_DOZE && wake == at + 1015000);
    ps_set_maximum(&p, false, at + 20000);
    assert(!p.beacon_deadline && ps_poll(&p, at + 20000, &wake) == PS_SEND_WAKE);
    ps_complete(&p, true, at + 21000);
    at += 204800;
    ps_beacon(&p, dtim, 10, at);
    assert(ps_poll(&p, at, &wake) == PS_SEND_SLEEP);
    ps_complete(&p, true, at + 1000);
    assert(ps_poll(&p, at + 1000, &wake) == PS_DOZE && wake == at + 195800);
    puts("PASS  Modem sleep policy changes discard old deadlines and restore DTIM listening");
}

static void shared_deadline(void)
{
    power_save_t p = begin();
    ps_complete(&p, true, t + 51000);
    assert(ps_poll(&p, t + 51000, &wake) == PS_DOZE && wake == t + 195800);
    assert(ps_limit_doze(&p, t + 51000, wake, t + 95000) == t + 95000);
    assert(ps_poll(&p, t + 95000, &wake) == PS_DOZE && wake == t + 195800);
    assert(!ps_limit_doze(&p, t + 95000, wake, 0)); // Window opening.
    assert(ps_poll(&p, t + 120000, &wake) == PS_DOZE && wake == t + 195800);
    assert(ps_limit_doze(&p, t + 120000, wake, t + 201000) == t + 195800);
    assert(!p.wake_at && ps_poll(&p, t + 196000, &wake) == PS_WAIT);
    assert(ps_poll(&p, t + 228800, &wake) == PS_SEND_WAKE && p.missed == 1);

    p = begin();
    ps_complete(&p, true, t + 51000);
    assert(ps_poll(&p, t + 51000, &wake) == PS_DOZE);
    assert(!ps_limit_doze(&p, t + 51000, wake, t + 54000));
    ps_activity(&p, t + 53000);
    assert(ps_poll(&p, t + 53000, &wake) == PS_SEND_WAKE);
    puts("PASS  ESP-NOW windows split a doze without losing the TIM, local traffic or missed-beacon recovery");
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
    ps_complete(&p, true, at + 52000);
    // A successful buffered wake cannot grant a later local wake an early retry.
    ps_activity(&p, at + 53000);
    assert(ps_poll(&p, at + 53000, &wake) == PS_SEND_WAKE);
    ps_complete(&p, false, at + 54000);
    assert(ps_poll(&p, at + 64000, &wake) == PS_WAIT);
    assert(p.wake_failures == 1 && !p.tim_retries);

    p = begin();
    ps_activity(&p, t + 50100); // TX enqueued before PM=1 confirmation
    ps_complete(&p, true, t + 51000);
    assert(ps_poll(&p, t + 51000, &wake) == PS_SEND_WAKE);
    p = buffered();
    ps_activity(&p, t + 65000); // Early wake for local TX
    assert(ps_poll(&p, t + 65000, &wake) == PS_SEND_WAKE);
    puts("PASS  Buffered unicast and local TX wake the AP even during a PM transition");
}

static void buffered_wake_retry(void)
{
    const int64_t at = t + 204800;
    sta_tim_t tim = dtim;
    tim.unicast = true;
    power_save_t p = buffered();
    ps_beacon(&p, tim, STA_DEFAULT_LISTEN_INTERVAL, at);
    assert(ps_poll(&p, at, &wake) == PS_SEND_WAKE);
    ps_complete(&p, false, at);
    assert(ps_poll(&p, at + 9999, &wake) == PS_WAIT && !wake);
    assert(ps_poll(&p, at + 10000, &wake) == PS_SEND_WAKE && !wake);
    ps_complete(&p, true, at + 11000);
    assert(p.mode == PS_ACTIVE && !p.wake_requested && p.failures == 1);
    assert(p.wake_failures == 1 && p.tim_retries == 1);
    // A successful retry must not shorten the recovery hold.
    ps_beacon(&p, dtim, STA_DEFAULT_LISTEN_INTERVAL, at + 102400);
    assert(ps_poll(&p, at + 102400, &wake) == PS_WAIT);

    p = buffered();
    ps_beacon(&p, tim, STA_DEFAULT_LISTEN_INTERVAL, at);
    assert(ps_poll(&p, at, &wake) == PS_SEND_WAKE);
    ps_complete(&p, false, at);
    assert(ps_poll(&p, at + 10000, &wake) == PS_SEND_WAKE);
    ps_complete(&p, false, at + 11000);
    // Continuing TIM indications must not enable another early retry.
    for (int i = 1; i <= 9; ++i) {
        ps_beacon(&p, tim, STA_DEFAULT_LISTEN_INTERVAL, at + i * 102400);
        assert(ps_poll(&p, at + i * 102400, &wake) == PS_WAIT && !wake);
    }
    assert(ps_poll(&p, at + 1010999, &wake) == PS_WAIT);
    assert(ps_poll(&p, at + 1011000, &wake) == PS_SEND_WAKE);
    ps_complete(&p, true, at + 1012000);
    assert(p.mode == PS_ACTIVE && p.failures == 2);
    assert(p.wake_failures == 2 && p.tim_retries == 1);

    // A local wake without a unicast indication keeps the regular delay.
    p = buffered();
    ps_activity(&p, at);
    assert(ps_poll(&p, at, &wake) == PS_SEND_WAKE);
    ps_complete(&p, false, at);
    assert(ps_poll(&p, at + 999999, &wake) == PS_WAIT);
    assert(ps_poll(&p, at + 1000000, &wake) == PS_SEND_WAKE);
    assert(p.wake_failures == 1 && !p.tim_retries);
    puts("PASS  One early retry for buffered unicast preserves the hold and repeated-failure backoff");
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
    assert(p.wake_failures == 1 && !p.tim_retries);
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

#ifdef CONFIG_CEDARMAC_UAPSD
static power_save_t trigger(uint8_t mask, bool unicast, int64_t at)
{
    power_save_t p = buffered();
    p.uapsd = mask;
    sta_tim_t announcement = dtim;
    announcement.unicast = unicast;
    ps_beacon(&p, announcement, 1, at);
    assert(ps_poll(&p, at, &wake) == PS_SEND_TRIGGER && !wake && p.triggers == 1);
    assert(ps_poll(&p, at, &wake) == PS_WAIT && p.triggering && p.service_until);
    return p;
}

static void service_periods(void)
{
    int64_t at = t + 204800;
    power_save_t p = trigger(WMM_UAPSD_ALL, true, at);
    assert(p.buffered == 1);
    ps_complete(&p, true, at + 100);
    assert(ps_poll(&p, at + 200, &wake) == PS_WAIT && !wake);
    assert(ps_delivery(&p, WMM_UAPSD_VI, false, true, false, at + 300));
    assert(ps_poll(&p, at + 400, &wake) == PS_WAIT);
    assert(ps_delivery(&p, WMM_UAPSD_BE, true, true, false, at + 500));
    assert(ps_poll(&p, at + 600, &wake) == PS_SEND_TRIGGER && p.triggers == 2);
    // RX can deliver EOSP before TX completion, even with a lost ACK.
    assert(ps_delivery(&p, WMM_UAPSD_BE, true, false, false, at + 700));
    ps_complete(&p, false, at + 800);
    assert(ps_poll(&p, at + 900, &wake) == PS_DOZE && wake == at + 93400);
    assert(!p.failures && p.ended == 2 && p.delivered == 3 && !p.recoveries);

    p = trigger(WMM_UAPSD_VO, false, at);
    ps_complete(&p, true, at + 1);
    assert(!ps_delivery(&p, WMM_UAPSD_BE, true, false, false, at + 2));
    assert(ps_poll(&p, at + 3, &wake) == PS_WAIT);
    assert(ps_delivery(&p, WMM_UAPSD_VO, true, false, true, at + 4));
    assert(ps_poll(&p, at + 5, &wake) == PS_DOZE && !p.delivered && p.ended == 1);
    p = buffered();
    p.uapsd = WMM_UAPSD_VO;
    sta_tim_t legacy = dtim;
    legacy.unicast = true;
    ps_beacon(&p, legacy, 1, at);
    assert(ps_poll(&p, at, &wake) == PS_SEND_WAKE && !p.triggers);
    ps_complete(&p, false, at);
    assert(p.wake_failures == 1 && p.tim_retries == 1);
    assert(ps_poll(&p, at + 10000, &wake) == PS_SEND_WAKE);
    p = buffered();
    p.uapsd = WMM_UAPSD_ALL;
    ps_beacon(&p, dtim, 1, at);
    assert(ps_poll(&p, at, &wake) == PS_DOZE && !p.triggers);
    puts("PASS  U-APSD EOSP, follow-up triggers, mixed legacy TIM and early RX completion");
}

static void service_recovery(void)
{
    int64_t at = t + 204800;
    power_save_t p = trigger(WMM_UAPSD_ALL, true, at);
    ps_complete(&p, false, at + 100);
    assert(ps_poll(&p, at + 200, &wake) == PS_SEND_WAKE && p.failures == 1 && p.recoveries == 1);
    assert(!p.wake_failures && !p.tim_retries);
    ps_complete(&p, false, at + 300);
    assert(p.wake_failures == 1 && !p.tim_retries);
    assert(ps_poll(&p, at + 10300, &wake) == PS_WAIT);
    p = trigger(WMM_UAPSD_ALL, true, at);
    ps_complete(&p, true, at + 100);
    int64_t limit = p.service_until;
    assert(ps_poll(&p, limit - 1, &wake) == PS_WAIT);
    assert(ps_poll(&p, limit, &wake) == PS_SEND_WAKE && p.recoveries == 1);
    p = trigger(WMM_UAPSD_ALL, true, at);
    ps_complete(&p, true, at + 100);
    assert(ps_delivery(&p, WMM_UAPSD_VO, true, false, true, at + 200));
    assert(ps_poll(&p, at + 300, &wake) == PS_SEND_WAKE && p.recoveries == 1);
    p = trigger(WMM_UAPSD_ALL, true, at);
    ps_activity(&p, at + 10);
    ps_complete(&p, true, at + 20);
    assert(ps_poll(&p, at + 30, &wake) == PS_SEND_WAKE && !p.service_until);
    p = trigger(WMM_UAPSD_ALL, true, at);
    for (int i = 1; i <= 4; ++i) {
        ps_complete(&p, true, at + 100 * i);
        assert(ps_delivery(&p, WMM_UAPSD_BE, true, true, false, at + 100 * i + 10));
        assert(ps_poll(&p, at + 100 * i + 20, &wake) == (i == 4 ? PS_SEND_WAKE : PS_SEND_TRIGGER));
    }
    assert(p.recoveries == 1 && p.triggers == 4);
    puts("PASS  U-APSD wakes for missed ACK, missing EOSP, management, local work and long bursts");
}
#endif

int main(void)
{
#ifdef CONFIG_CEDARMAC_UAPSD
    service_periods();
    service_recovery();
#endif
    schedules();
    maximum();
    bounds();
    all_intervals();
    policy_changes();
    shared_deadline();
    traffic();
    failures();
    buffered_wake_retry();
}
