// SPDX-License-Identifier: MIT
#include "power_save.h"

enum {
    IDLE_US = 50000,
    GROUP_US = 15000,
    WAKE_GUARD_US = 9000,
    MIN_DOZE_US = 5000,
    DTIM_LIMIT_US = 512000,
    // Leave half the link timeout for missed-beacon recovery.
    LISTEN_LIMIT_US = STA_LINK_TIMEOUT_MS * 1000 / 2,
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

void ps_set_maximum(power_save_t *ps, bool maximum, int64_t now)
{
    if (maximum != ps->maximum) {
        ps->maximum = maximum;
        ps->wake_at = ps->beacon_deadline = 0;
        ps_activity(ps, now);
    }
}

void ps_beacon(power_save_t *ps, sta_tim_t tim, uint16_t listen_interval, int64_t now)
{
    uint32_t interval = tim.interval_tu * 1024u;
    uint32_t limit = ps->maximum ? LISTEN_LIMIT_US : DTIM_LIMIT_US;
    if (!listen_interval || tim.count >= tim.period || !interval || interval > limit) {
        ps->wake_at = ps->beacon_deadline = 0;
        ps_activity(ps, now);
        return;
    }
    // Minimum mode also listens at every DTIM. Maximum mode may skip
    // DTIMs, but still handles traffic indicated by any beacon we hear.
    unsigned n = listen_interval;
    unsigned to_dtim = tim.count ? tim.count : tim.period;
    if (!ps->maximum && n > to_dtim) {
        n = to_dtim;
    }
    // Clamp before multiplying two potentially large values. Keep the
    // deadline on a beacon boundary even for a 65535-beacon request.
    unsigned available = limit / interval;
    if (n > available) {
        n = available;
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
    int64_t until = ps->wake_at;
    if (ps->mode == PS_BUFFERED && ps->keepalive_at < until) {
        until = ps->keepalive_at;
    }
    if (now < ps->idle_until || now < ps->group_until || until < now + MIN_DOZE_US) {
        return PS_WAIT;
    }
    if (ps->mode == PS_ACTIVE) {
        ps->mode = PS_ENTERING;
        return PS_SEND_SLEEP;
    }
    // Consume the TIM. Only an explicit split at an earlier scheduled
    // radio deadline can leave part of the same opportunity available.
    *wake_at = until;
    ps->wake_at = 0;
    return PS_DOZE;
}

int64_t ps_limit_doze(power_save_t *ps, int64_t now, int64_t wake_at, int64_t limit)
{
    if (limit >= wake_at) {
        return wake_at;
    }
    if (ps->mode != PS_BUFFERED || ps->wake_requested) {
        return 0;
    }
    ps->wake_at = wake_at;
    return limit >= now + MIN_DOZE_US ? limit : 0;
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
