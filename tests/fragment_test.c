// SPDX-License-Identifier: MIT
#include "dot11.h"
#include "fragment.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static void pieces(unsigned count, unsigned last, bool protected)
{
    uint8_t body[FRAGMENT_MAX_LLC] = {0xaa, 0xaa, 3, 0, 0, 0, 8, 0};
    for (unsigned i = 8; i < sizeof(body); ++i) {
        body[i] = i;
    }
    int64_t now = INT64_C(1) << 34;
    uint8_t f[QOS_HEADER + 8] = {FC_QOS_DATA, FROM_DS | MORE_FRAG, [RA] = 2,
        [TA] = 4, [ADDR3] = 6, [HEADER] = 5};
    fragment_rx_t *slot = NULL;
    if (protected) {
        f[1] |= PROTECTED;
    }
    unsigned offset = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned n = (sizeof(body) - last) / (count - 1);
        if (i == count - 1) {
            f[1] &= ~MORE_FRAG;
            n = sizeof(body) - offset;
        }
        put16(f + SEQUENCE, 0xfff0 | i);
        unsigned pn = 65535 + i;
        put16(f + QOS_HEADER, pn);
        put16(f + QOS_HEADER + 4, pn >> 16);
        assert(fragment_eligible(f, sizeof(f), false));
        fragment_rx_t *done = fragment_receive(&slot, f, body + offset, n, 1, now + i);
        offset += n;
        if (i < count - 1) {
            assert(slot && !done && slot->length == offset);
            f[1] |= RETRY;
            assert(!fragment_receive(&slot, f, body + offset - n, n, 1, now + i));
            assert(slot->length == offset);
            f[1] &= ~RETRY;
        } else {
            assert(!slot && done && done->length == sizeof(body));
            assert(!memcmp(done->body, body, sizeof(body)));
            fragment_clear(&done);
        }
    }
}

static void lifetime(void)
{
    uint8_t f[HEADER + 8] = {FC_DATA, TO_DS | MORE_FRAG, [RA] = 2, [TA] = 4, [ADDR3] = 6,
        [HEADER] = 0xaa, 0xaa, 3, 0, 0, 0, 8, 0};
    fragment_rx_t *slot = NULL;
    assert(!fragment_eligible(f, sizeof(f), true) && fragment_eligible(f, sizeof(f), false));
    assert(!fragment_receive(&slot, f, f + HEADER, 8, 3, 10) && slot);
    fragment_expire(&slot, 9 + FRAGMENT_LIFETIME_MS);
    assert(slot);
    fragment_expire(&slot, 10 + FRAGMENT_LIFETIME_MS);
    assert(!slot);
    assert(!fragment_receive(&slot, f, f + HEADER, 8, 3, 1000) && slot);
    f[1] &= ~MORE_FRAG;
    put16(f + SEQUENCE, 1);
    // A new association cannot finish an earlier peer's partial MSDU.
    assert(!fragment_receive(&slot, f, f + HEADER, 8, 4, 1001));
    fragment_clear(&slot);
    assert(!slot);
}

int main(void)
{
    for (unsigned count = 2; count <= 16; ++count) {
        pieces(count, 1, true);
        pieces(count, 23, false);
    }
    lifetime();
    puts("PASS  Unicast reassembly with 2–16 pieces, repeats, packet number carry and expiration");
}
