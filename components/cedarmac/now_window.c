// SPDX-License-Identifier: MIT
#include "now_window.h"

// Budget time to reacquire the APB lock and restart the PHY. Keep the
// event itself on the requested boundary, after the receiver is ready.
enum { STARTUP_US = 5000, TBTT_LEAD_US = 2500 };

bool now_window_full(const now_window_t *w)
{
    return w->window_ms && w->window_ms >= w->interval_ms;
}

static bool aligned(const now_window_t *w)
{
    // A conventional 100 ms request follows 100 TU (102.4 ms)
    // beacons. Preserve sub-beacon schedules on the local timer.
    return w->beacon_us && w->interval_ms >= w->beacon_us / 1024;
}

static int64_t align_up(const now_window_t *w, int64_t time)
{
    int64_t delta = (w->tbtt - time) % w->beacon_us;
    return time + (delta < 0 ? delta + w->beacon_us : delta);
}

void now_window_sync(now_window_t *w, int64_t now, uint64_t tsf, uint16_t tu)
{
    if (!tu) {
        if (w->beacon_us) {
            w->next = w->beacon_us = 0;
        }
        return;
    }
    w->beacon_us = tu * 1024u;
    // Work in local time. Never add the AP's untrusted 64-bit clock to
    // a deadline. Lead the target beacon as on the reference ESP32.
    w->tbtt = now - (int64_t)(tsf % w->beacon_us) - TBTT_LEAD_US;
    if (w->next && aligned(w)) {
        // Correct drift against the nearest boundary without repeatedly
        // postponing a due event or changing the current window length.
        w->next = align_up(w, w->next - w->beacon_us / 2);
    }
}

now_plan_t now_window_poll(now_window_t *w, int64_t now)
{
    now_plan_t plan = {0};
    if (!w->interval_ms) {
        plan.until = w->window_ms ? 0 : INT64_MAX;
        return plan;
    }
    unsigned requested = w->interval_ms * 1000u;
    unsigned width = w->window_ms * 1000u;
    if (!w->next) {
        plan.start = true;
        w->close = now + width;
        w->next = now + requested;
        if (aligned(w)) {
            w->next = align_up(w, w->next);
        }
    } else if (now >= w->next) {
        // Skip missed periods in constant time. Delayed callbacks and
        // unrelated interrupts must never move the next boundary.
        unsigned period = requested;
        if (aligned(w)) {
            period = ((requested + w->beacon_us - 1) / w->beacon_us) * w->beacon_us;
        }
        unsigned late = (now - w->next) % period;
        w->next = now + period - late;
        w->close = now - late + width;
        plan.start = !width || late < width;
    }
    plan.edge = w->next;
    if (!width) {
        // Post the interval event without reserving an early RX guard.
        plan.until = w->next;
        return plan;
    }
    if (now_window_full(w)) {
        return plan;
    }
    if (now < w->close) {
        if (w->close < plan.edge) {
            plan.edge = w->close;
        }
    } else if (w->next - now > STARTUP_US) {
        plan.until = w->next - STARTUP_US;
    }
    return plan;
}
