// SPDX-License-Identifier: MIT
#include "now.h"
#include "esp32_radio.h"
#include "esp_timer.h"

// This build has no station association or beacon schedule to suspend.
// The peer table holds the request until the worker returns home.
unsigned now_service_visit(uint8_t *channel, uint8_t *home)
{
    static int64_t deadline;
    static unsigned retries;
    now_visit_t v;
    if (!now_visit_pending(&v)) {
        if (*channel != *home && esp32_radio_tune(*home, 0) == ESP_OK) {
            *channel = *home;
            now_home(*home, true, false);
        }
        return 50;
    }
    if (!v.cancelled && !deadline &&
        (*channel == v.channel || esp32_radio_tune(v.channel, 0) == ESP_OK)) {
        *channel = v.channel;
        deadline = esp_timer_get_time() + (int64_t)v.duration * 1000;
        now_visit_start();
    }
    int64_t left = deadline - esp_timer_get_time();
    if (!v.cancelled && left > 0) {
        return left > 50000 ? 50 : (left + 999) / 1000;
    }
    if (!now_visit_drain()) {
        return 1;
    }
#ifdef NOW_RECOVERY_CLIENT
    if (v.recovering) {
        // A reply can only commit the channel after DMA releases it.
        now_recovery_action_t action = now_recovery_advance(home, deadline != 0);
        if (action != NOW_RESTORE) {
            deadline = retries = 0;
            return action == NOW_TRY_NEXT ? 1 : 50;
        }
    }
#endif
    if (*channel != *home) {
        if (esp32_radio_tune(*home, 0) == ESP_OK) {
            *channel = *home;
        } else if (++retries < 3) {
            return 1;
        }
    }
    bool completed = deadline && *channel == *home;
    deadline = retries = 0;
    bool cancelled = now_visit_end(*channel == *home);
#ifdef NOW_RECOVERY_CLIENT
    if (v.recovering) {
        return 50;
    }
#endif
    now_report_visit(&v, completed && !cancelled);
    return 50;
}
