// SPDX-License-Identifier: MIT
// Small single-threaded port of the hostap OS and timer interfaces.
#include "includes.h"
#include "common.h"
#include "eloop.h"
#include "personal.h"
#ifdef ESP_PLATFORM
#include "esp_random.h"
#include "esp_timer.h"
#else
#include <time.h>
#endif

void *os_zalloc(size_t size)
{
    return calloc(1, size);
}

void *os_memdup(const void *src, size_t len)
{
    void *copy = malloc(len);
    return copy ? memcpy(copy, src, len) : NULL;
}

int os_memcmp_const(const void *a, const void *b, size_t len)
{
    const volatile uint8_t *x = a, *y = b;
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= x[i] ^ y[i];
    }
    return diff;
}

int os_get_random(unsigned char *buf, size_t len)
{
#ifdef ESP_PLATFORM
    // The radio is active when the supplicant requests each SNonce.
    esp_fill_random(buf, len);
    return 0;
#else
    return getentropy(buf, len);
#endif
}

static int64_t monotonic_us(void)
{
#ifdef ESP_PLATFORM
    return esp_timer_get_time();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#endif
}

int os_get_reltime(struct os_reltime *t)
{
    int64_t now = monotonic_us();
    t->sec = now / 1000000;
    t->usec = now % 1000000;
    return 0;
}

typedef struct {
    int64_t deadline;
    eloop_timeout_handler handler;
    void *ctx, *data;
} wpa_timer_t;

// The station task owns the supplicant, including PMKSA and rekey callbacks.
static wpa_timer_t timers[4];

int eloop_register_timeout(unsigned int secs, unsigned int usecs, eloop_timeout_handler fn,
                           void *ctx, void *data)
{
    for (size_t i = 0; i < ARRAY_SIZE(timers); ++i) {
        if (!timers[i].handler) {
            timers[i] = (wpa_timer_t){monotonic_us() + (int64_t)secs * 1000000 + usecs,
                                      fn, ctx, data};
            return 0;
        }
    }
    return -1;
}

int eloop_cancel_timeout(eloop_timeout_handler fn, void *ctx, void *data)
{
    int removed = 0;
    for (size_t i = 0; i < ARRAY_SIZE(timers); ++i) {
        if (timers[i].handler == fn && (ctx == ELOOP_ALL_CTX || timers[i].ctx == ctx) &&
            (data == ELOOP_ALL_CTX || timers[i].data == data)) {
            timers[i] = (wpa_timer_t){0};
            ++removed;
        }
    }
    return removed;
}

void personal_poll(void)
{
    const int64_t now = monotonic_us();
    for (size_t i = 0; i < ARRAY_SIZE(timers); ++i) {
        wpa_timer_t timer = timers[i];
        if (timer.handler && now >= timer.deadline) {
            timers[i] = (wpa_timer_t){0};
            timer.handler(timer.ctx, timer.data);
        }
    }
}
