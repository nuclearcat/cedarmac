// SPDX-License-Identifier: MIT
#include "rx_window.h"

#include <stdlib.h>
#include <string.h>

enum { MASK = 4095, HALF = 2048 };
_Static_assert((MASK + 1) % RX_WINDOW == 0, "slot indices must wrap with sequence numbers");

void rx_window_start(rx_window_t *w, uint16_t start, unsigned size, rx_release_t release, void *ctx)
{
    *w = (rx_window_t){
        .head = start & MASK, .size = size && size < RX_WINDOW ? size : RX_WINDOW,
        .release = release, .ctx = ctx,
    };
}

void rx_window_clear(rx_window_t *w)
{
    for (unsigned i = 0; i < RX_WINDOW; ++i) {
        free((void *)w->slots[i].frame.bytes);
    }
    *w = (rx_window_t){0};
}

// Advance past 'skip' positions, releasing buffered packets in sequence.
// Then release every contiguous successor. Avoid iterating across large gaps.
static void advance(rx_window_t *w, unsigned skip, int64_t now)
{
    while (w->queued) {
        unsigned i = w->head % RX_WINDOW;
        rx_mpdu_t frame = w->slots[i].frame;
        if (!frame.bytes && !skip) {
            break;
        }
        w->head = (w->head + 1) & MASK;
        if (skip) {
            --skip;
        }
        if (frame.bytes) {
            w->slots[i].frame.bytes = NULL;
            --w->queued;
            w->release(w->ctx, &frame, now);
            free((void *)frame.bytes);
        } else {
            ++w->skipped;
        }
    }
    w->head = (w->head + skip) & MASK;
    w->skipped += skip;
}

bool rx_window_push(rx_window_t *w, uint16_t seq, const rx_mpdu_t *frame, int64_t now)
{
    unsigned ahead = (seq - w->head) & MASK;
    if (!w->size || ahead >= HALF) {
        ++w->duplicate;
        return false;
    }
    if (ahead >= w->size) {
        advance(w, ahead - w->size + 1, now);
    }
    if (seq == w->head) {
        w->head = (w->head + 1) & MASK;
        bool delivered = w->release(w->ctx, frame, now);
        advance(w, 0, now);
        return delivered;
    }
    unsigned i = seq % RX_WINDOW;
    if (w->slots[i].frame.bytes) {
        ++w->duplicate;
        return false;
    }
    uint8_t *copy = malloc(frame->len);
    if (!copy) {
        ++w->no_memory;
        return false;
    }
    memcpy(copy, frame->bytes, frame->len);
    w->slots[i].time = now;
    w->slots[i].frame = *frame;
    w->slots[i].frame.bytes = copy;
    ++w->queued;
    ++w->delayed;
    return false;
}

void rx_window_bar(rx_window_t *w, uint16_t start, int64_t now)
{
    unsigned ahead = (start - w->head) & MASK;
    if (w->size && ahead < HALF) {
        unsigned before = w->skipped;
        advance(w, ahead, now);
        w->skipped_bar += w->skipped - before;
    }
}

void rx_window_poll(rx_window_t *w, int64_t now)
{
    if (!w->queued) {
        return;
    }
    // A later packet can have arrived earlier. Skip up to the furthest
    // expired packet so that each wait is bounded independently.
    for (unsigned offset = w->size - 1; offset; --offset) {
        unsigned i = (w->head + offset) % RX_WINDOW;
        if (w->slots[i].frame.bytes && now - w->slots[i].time >= RX_GAP_MS) {
            unsigned before = w->skipped;
            advance(w, offset, now);
            w->skipped_timeout += w->skipped - before;
            break;
        }
    }
}
