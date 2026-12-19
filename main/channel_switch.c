// SPDX-License-Identifier: MIT
#include "channel_switch.h"
#include "ie.h"

enum {
    CHANNEL_SWITCH = 37, EXTENDED_SWITCH = 60, OFFSET = 62,
    SPECTRUM = 0, PUBLIC = 4, SWITCH_ACTION = 4, BEACON_FIELDS = 12,
};

static bool operating_class(uint8_t op, uint8_t channel)
{
    // Global 2.4 GHz operating classes. Follow the primary at 20 MHz.
    return (op == 81 && channel <= 13) || (op == 83 && channel <= 9) ||
           (op == 84 && channel >= 5 && channel <= 13);
}

bool channel_announcement(channel_switch_t *next, const uint8_t *body, size_t n,
                          bool beacon, uint16_t interval_tu, int64_t now)
{
    if (!interval_tu) {
        return false;
    }
    uint64_t interval_us = interval_tu * 1024u;
    uint64_t elapsed_us = 0;
    const uint8_t *basic = NULL, *extended = NULL, *offset = NULL;
    size_t fixed;
    if (beacon) {
        fixed = BEACON_FIELDS;
        if (n < fixed) {
            return false;
        }
        uint64_t tsf = 0;
        for (unsigned i = 0; i < 8; ++i) {
            tsf |= (uint64_t)body[i] << (8 * i);
        }
        elapsed_us = tsf % interval_us;
    } else {
        if (n < 2 || body[1] != SWITCH_ACTION || (body[0] != SPECTRUM && body[0] != PUBLIC)) {
            return false;
        }
        fixed = 2;
        if (body[0] == PUBLIC) {
            fixed += 4;
            if (n < fixed) {
                return false;
            }
            extended = body + 2;
        }
    }
    ie_reader_t r = {body + fixed, n - fixed};
    const uint8_t *ie;
    while ((ie = ie_next(&r))) {
        switch (ie[0]) {
        case CHANNEL_SWITCH:
            if (basic || ie[1] != 3) {
                return false;
            }
            basic = ie + 2;
            break;
        case EXTENDED_SWITCH:
            if (extended || ie[1] != 4) {
                return false;
            }
            extended = ie + 2;
            break;
        case OFFSET:
            if (offset || ie[1] != 1 || (ie[2] != 0 && ie[2] != 1 && ie[2] != 3)) {
                return false;
            }
            offset = ie + 2;
            break;
        }
    }
    if (r.left || (!basic && !extended) ||
        (!beacon && body[0] == SPECTRUM && !basic) ||
        (extended && !operating_class(extended[1], extended[2]))) {
        return false;
    }
    uint8_t mode = basic ? basic[0] : extended[0];
    uint8_t target = basic ? basic[1] : extended[2];
    uint8_t count = basic ? basic[2] : extended[3];
    if (mode > 1 || !target || target > 13 ||
        (extended && (mode != extended[0] || target != extended[2] || count != extended[3])) ||
        (offset && ((*offset == 1 && target > 9) || (*offset == 3 && target < 5)))) {
        return false;
    }
    // Count 1 means the next TBTT. Count 0 permits an immediate move.
    int64_t delay = count ? (count * interval_us - elapsed_us + 999) / 1000 : 0;
    if (delay > 30000 || now > INT64_MAX - delay) {
        return false;
    }
    *next = (channel_switch_t){.target = target, .quiet = mode, .due_ms = now + delay};
    return true;
}
