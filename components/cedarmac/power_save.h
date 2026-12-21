// SPDX-License-Identifier: MIT
#pragma once

#include "station.h"

// The AP can still be buffering packets while our PHY is on for a beacon.
// Only the radio task changes this state. All deadlines use monotonic us.
typedef enum { PS_ACTIVE, PS_ENTERING, PS_BUFFERED, PS_LEAVING } ps_mode_t;
typedef enum { PS_WAIT, PS_SEND_SLEEP, PS_SEND_WAKE, PS_SEND_TRIGGER, PS_DOZE } ps_action_t;
typedef struct {
    ps_mode_t mode;
    bool maximum, wake_requested, buffered_wake;
    int64_t idle_until, group_until, retry_at, keepalive_at;
    int64_t wake_at, beacon_deadline;
    unsigned missed, failures, buffered, wake_failures, tim_retries;
#ifdef CONFIG_CEDARMAC_UAPSD
    uint8_t uapsd, periods;
    bool trigger, triggering;
    int64_t service_until;
    unsigned triggers, delivered, ended, recoveries;
#endif
} power_save_t;

void ps_activity(power_save_t *ps, int64_t now);
void ps_group(power_save_t *ps, int64_t now);
// Change the schedule only on the radio task. Wait for a fresh TIM.
void ps_set_maximum(power_save_t *ps, bool maximum, int64_t now);
void ps_beacon(power_save_t *ps, sta_tim_t tim, uint16_t listen_interval, int64_t now);
// Call only after draining the MAC. A send action reserves one transition
// until ps_complete. A doze consumes the current beacon's sleep opportunity.
ps_action_t ps_poll(power_save_t *ps, int64_t now, int64_t *wake_at);
// Split an admitted doze at an earlier radio deadline. The original
// beacon or keepalive must still be served after the temporary wake.
int64_t ps_limit_doze(power_save_t *ps, int64_t now, int64_t wake_at, int64_t limit);
void ps_complete(power_save_t *ps, bool acknowledged, int64_t now);
#ifdef CONFIG_CEDARMAC_UAPSD
// Called only for accepted unicast QoS frames from the current AP.
bool ps_delivery(power_save_t *ps, uint8_t ac, bool eosp, bool more, bool empty, int64_t now);
#endif
