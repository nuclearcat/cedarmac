// SPDX-License-Identifier: MIT
// Small single-threaded port of the hostap OS and timer interfaces.
#include "includes.h"
#include "common.h"
#include "port.h"
#include "personal.h"
#include <sys/time.h>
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

unsigned long os_random(void)
{
    unsigned long n;
    if (os_get_random((uint8_t *)&n, sizeof(n))) {
        abort();
    }
    return n;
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

int os_get_time(struct os_time *t)
{
    struct timeval now;
    if (gettimeofday(&now, NULL)) {
        return -1;
    }
    t->sec = now.tv_sec;
    t->usec = now.tv_usec;
    return 0;
}

typedef struct {
    int64_t deadline;
    eloop_timeout_handler handler;
    void *ctx, *data;
    unsigned seconds;
} wpa_timer_t;

// One task owns the timers. The AP also has per-client handshake timers,
// deferred state changes and a group rekey timer.
#if !defined(ESP_PLATFORM) || defined(CONFIG_CEDARMAC_SOFTAP) || defined(CONFIG_CEDARMAC_APSTA) || defined(CONFIG_CEDARMAC_IDF_API)
static wpa_timer_t timers[24];
#else
static wpa_timer_t timers[4];
#endif

eloop_timeout_handler cedar_timer_handler(void *owner, unsigned seconds)
{
    eloop_timeout_handler match = NULL;
    for (size_t i = 0; i < ARRAY_SIZE(timers); ++i) {
        const wpa_timer_t *t = &timers[i];
        if (t->handler && t->ctx == owner && !t->data && seconds && t->seconds == seconds) {
            if (match) {
                return NULL;
            }
            match = t->handler;
        }
    }
    return match;
}

int eloop_register_timeout(unsigned int secs, unsigned int usecs, eloop_timeout_handler fn,
                           void *ctx, void *data)
{
    for (size_t i = 0; i < ARRAY_SIZE(timers); ++i) {
        if (!timers[i].handler) {
            timers[i] = (wpa_timer_t){monotonic_us() + (int64_t)secs * 1000000 + usecs,
                                      fn, ctx, data, usecs ? 0 : secs};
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

static int adjust_timeout(unsigned int secs, unsigned int usecs, eloop_timeout_handler fn,
                          void *ctx, void *data, bool extend)
{
    int64_t deadline = monotonic_us() + (int64_t)secs * 1000000 + usecs;
    for (size_t i = 0; i < ARRAY_SIZE(timers); ++i) {
        wpa_timer_t *timer = &timers[i];
        if (timer->handler == fn && timer->ctx == ctx && timer->data == data) {
            if (extend ? timer->deadline >= deadline : timer->deadline <= deadline) {
                return 0;
            }
            timer->deadline = deadline;
            return 1;
        }
    }
    return -1;
}

int eloop_deplete_timeout(unsigned int secs, unsigned int usecs, eloop_timeout_handler fn,
                          void *ctx, void *data)
{
    return adjust_timeout(secs, usecs, fn, ctx, data, false);
}

int eloop_replenish_timeout(unsigned int secs, unsigned int usecs, eloop_timeout_handler fn,
                            void *ctx, void *data)
{
    return adjust_timeout(secs, usecs, fn, ctx, data, true);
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
