// SPDX-License-Identifier: MIT
#include "power_save.h"

enum {
    IDLE_US = 50000,
    GROUP_US = 15000,
    WAKE_GUARD_US = 9000,
    MIN_DOZE_US = 5000,
    MAX_INTERVAL_US = 512000,
    BEACON_GRACE_US = 24000,
    KEEPALIVE_US = 10000000,
    RECOVERY_US = 1000000,
};

static void hold_active(power_save_t *ps, int64_t until)
{
    if (until > ps->idle_until) {
        ps->idle_until = until;
    }
    if (ps->mode != PS_ACTIVE) {
        ps->wake_requested = true;
    }
}

void ps_activity(power_save_t *ps, int64_t now)
{
    hold_active(ps, now + IDLE_US);
}

void ps_group(power_save_t *ps, int64_t now)
{
    // Group delivery follows the DTIM and does not require leaving PS.
    ps->group_until = now + GROUP_US;
}

void ps_beacon(power_save_t *ps, sta_tim_t tim, uint16_t listen_interval, int64_t now)
{
    uint32_t interval = tim.interval_tu * 1024u;
    if (!listen_interval || tim.count >= tim.period || !interval || interval > MAX_INTERVAL_US) {
        ps->wake_at = ps->beacon_deadline = 0;
        ps_activity(ps, now);
        return;
    }
    // Wake for the next DTIM. Listen earlier if the AP's cycle exceeds
    // our advertised listen interval or the local cap on one sleep.
    unsigned n = tim.count ? tim.count : tim.period;
    if (n > listen_interval) {
        n = listen_interval;
    }
    while (interval * n > MAX_INTERVAL_US) {
        --n;
    }
    int64_t next = now + interval * n;
    ps->wake_at = next - WAKE_GUARD_US;
    ps->beacon_deadline = next + BEACON_GRACE_US;
    if (tim.group) {
        ps_group(ps, now);
    }
    if (tim.unicast) {
        ps->buffered += ps->mode == PS_BUFFERED;
        ps_activity(ps, now);
    }
}

ps_action_t ps_poll(power_save_t *ps, int64_t now, int64_t *wake_at)
{
    *wake_at = 0;
    if (ps->mode == PS_ENTERING || ps->mode == PS_LEAVING) {
        return PS_WAIT;
    }
    if (ps->beacon_deadline && now >= ps->beacon_deadline) {
        // Never extrapolate a missing TIM. Tell the AP we are awake and
        // listen continuously until we have a new schedule.
        ps->missed += ps->mode == PS_BUFFERED;
        ps->wake_at = ps->beacon_deadline = 0;
        ps_activity(ps, now);
    }
    if (ps->mode == PS_BUFFERED && (ps->wake_requested || now >= ps->keepalive_at)) {
        if (now < ps->retry_at) {
            return PS_WAIT;
        }
        ps->mode = PS_LEAVING;
        return PS_SEND_WAKE;
    }
    if (now < ps->idle_until || now < ps->group_until ||
        ps->wake_at < now + MIN_DOZE_US) {
        return PS_WAIT;
    }
    if (ps->mode == PS_ACTIVE) {
        ps->mode = PS_ENTERING;
        return PS_SEND_SLEEP;
    }
    // Do not sleep twice on one TIM, including after an early task wake.
    *wake_at = ps->wake_at;
    ps->wake_at = 0;
    return PS_DOZE;
}

void ps_complete(power_save_t *ps, bool acknowledged, int64_t now)
{
    bool entering = ps->mode == PS_ENTERING;
    if (!entering && ps->mode != PS_LEAVING) {
        return;
    }
    if (!acknowledged) {
        // Even an unconfirmed PM=1 may have reached the AP. Explicitly
        // clear it. Stay awake and rate-limit further PM=0 attempts.
        ++ps->failures;
        ps->mode = PS_BUFFERED;
        ps->retry_at = entering ? now : now + RECOVERY_US;
        hold_active(ps, now + RECOVERY_US);
    } else if (entering) {
        ps->mode = PS_BUFFERED;
        ps->keepalive_at = now + KEEPALIVE_US;
        // An outbound packet may have arrived while waiting for the ACK.
    } else {
        ps->mode = PS_ACTIVE;
        ps->wake_requested = false;
        ps_activity(ps, now);
    }
}
