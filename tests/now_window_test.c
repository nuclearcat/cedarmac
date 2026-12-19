// SPDX-License-Identifier: MIT
#include "now_window.h"
#include <assert.h>
#include <stdio.h>

static void check(now_window_t *w, int64_t now, bool start, int64_t edge, int64_t until)
{
    now_plan_t p = now_window_poll(w, now);
    assert(p.start == start && p.edge == edge && p.until == until);
}

static void boundaries(void)
{
    now_window_t w = {.window_ms = UINT16_MAX};
    check(&w, 0, false, 0, 0);
    w.window_ms = 1;
    check(&w, 0, false, 0, 0);
    w.window_ms = 0;
    check(&w, 0, false, 0, INT64_MAX);
    w.interval_ms = 100;
    check(&w, 0, true, 100000, 95000);
    check(&w, 100000, true, 200000, 195000);
    w.window_ms = 100;
    check(&w, 200000, true, 300000, 0);
    w.window_ms = UINT16_MAX;
    check(&w, 299999, false, 300000, 0);
    check(&w, 300000, true, 400000, 0);
    puts("PASS  Default, zero, equal and overlapping ESP-NOW windows and independent events");
}

static void deadlines(void)
{
    now_window_t w = {.window_ms = 20, .interval_ms = 100};
    int64_t t = UINT32_MAX - 15000;
    check(&w, t, true, t + 20000, 0);
    check(&w, t, false, t + 20000, 0);
    check(&w, t + 19999, false, t + 20000, 0);
    check(&w, t + 20000, false, t + 100000, t + 95000);
    check(&w, t + 95000, false, t + 100000, 0);
    check(&w, t + 99999, false, t + 100000, 0);
    check(&w, t + 100010, true, t + 120000, 0);
    check(&w, t + 825000, false, t + 900000, t + 895000);
    check(&w, t + 1000001, true, t + 1020000, 0);
    puts("PASS  ESP-NOW startup guard, delayed events, skipped periods and 32-bit clock wrap");
}

static void periods(void)
{
    for (unsigned i = 1; i <= UINT16_MAX; ++i) {
        now_window_t w = {.window_ms = i / 2, .interval_ms = i};
        int64_t period = i * 1000, width = w.window_ms * 1000;
        int64_t t = INT64_C(86400000000) + i;
        now_plan_t p = now_window_poll(&w, t);
        assert(p.start && w.next == t + period);
        assert(p.edge == t + (width ? width : period));
        p = now_window_poll(&w, t + width);
        assert(!p.start && p.edge == t + period);
        assert(p.until == (period - width > 5000 ? t + period - 5000 : 0));
        t += 100003 * period;
        p = now_window_poll(&w, t + 10);
        assert(p.start && w.next == t + period);
    }
    puts("PASS  All 65535 nonzero ESP-NOW intervals retain phase across long delays");
}

int main(void)
{
    boundaries();
    deadlines();
    periods();
    return 0;
}
