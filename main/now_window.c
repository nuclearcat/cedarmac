// SPDX-License-Identifier: MIT
#include "now_window.h"

// Budget time to reacquire the APB lock and restart the PHY. Keep the
// event itself on the requested boundary, after the receiver is ready.
enum { STARTUP_US = 5000 };

bool now_window_full(const now_window_t *w)
{
    return w->window_ms && w->window_ms >= w->interval_ms;
}

now_plan_t now_window_poll(now_window_t *w, int64_t now)
{
    now_plan_t plan = {0};
    if (!w->interval_ms) {
        plan.until = w->window_ms ? 0 : INT64_MAX;
        return plan;
    }
    unsigned period = w->interval_ms * 1000u;
    unsigned width = w->window_ms * 1000u;
    if (!w->next) {
        w->next = now;
    }
    if (now >= w->next) {
        // Skip missed periods in constant time. Delayed callbacks and
        // unrelated interrupts must never move the next boundary.
        unsigned late = (now - w->next) % period;
        w->next = now + period - late;
        plan.start = !width || late < width;
    }
    plan.edge = w->next;
    if (now_window_full(w)) {
        return plan;
    }
    int64_t end = w->next - period + width;
    if (now < end) {
        plan.edge = end;
    } else if (w->next - now > STARTUP_US) {
        plan.until = w->next - STARTUP_US;
    }
    return plan;
}
