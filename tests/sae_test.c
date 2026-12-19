// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "sae_exchange.h"

static const uint8_t alice[6] = {2, 0, 1}, bob[6] = {2, 0, 2};
static const uint8_t ssid[] = "SAE test", phrase[] = "sample secret";

static cedar_sae_t *begin(bool ap, bool h2e, bool mismatch)
{
    return cedar_sae_start(ap ? bob : alice, ap ? alice : bob, ssid, sizeof(ssid) - 1,
                           phrase, sizeof(phrase) - 1 - mismatch, h2e);
}

static void exchange(bool h2e, bool mismatch)
{
    cedar_sae_t *a = begin(false, h2e, false), *b = begin(true, h2e, mismatch);
    assert(a && b && !cedar_sae_keys(a) && !cedar_sae_keys(b));
    uint8_t ac[CEDAR_SAE_MAX_BODY], bc[CEDAR_SAE_MAX_BODY];
    size_t len = cedar_sae_write(a, 1, ac, sizeof(ac));
    assert(len == 6 + CEDAR_SAE_COMMIT_LEN && ac[0] == 3 && ac[2] == 1);
    assert(ac[4] == (h2e ? CEDAR_SAE_HASH : 0) && ac[6] == 19);
    assert(!cedar_sae_write(a, 1, bc, len - 1));
    assert(cedar_sae_write(a, 1, bc, len) == len && !memcmp(ac, bc, len));
    assert(!cedar_sae_write(a, 2, bc, sizeof(bc)));
    assert(cedar_sae_write(b, 1, bc, sizeof(bc)) == len);
    assert(!cedar_sae_commit(a, bc + 6, len - 7));
    bc[6]++;
    assert(!cedar_sae_commit(a, bc + 6, len - 6));
    bc[6]--;
    assert(cedar_sae_commit(a, bc + 6, len - 6));
    assert(cedar_sae_commit(b, ac + 6, len - 6));
    assert(cedar_sae_commit(b, ac + 6, len - 6));
    ac[10] ^= 1;
    assert(!cedar_sae_commit(b, ac + 6, len - 6));
    assert(!cedar_sae_keys(a) && !cedar_sae_keys(b));
    len = cedar_sae_write(a, 2, ac, sizeof(ac));
    assert(len == 6 + CEDAR_SAE_CONFIRM_LEN && ac[0] == 3 && ac[2] == 2 && !ac[4]);
    assert(cedar_sae_write(b, 2, bc, sizeof(bc)) == len);
    assert(!cedar_sae_confirm(a, bc + 6, len - 7));
    assert(cedar_sae_confirm(a, bc + 6, len - 6) == !mismatch);
    assert(cedar_sae_confirm(b, ac + 6, len - 6) == !mismatch);
    const cedar_sae_keys_t *ka = cedar_sae_keys(a), *kb = cedar_sae_keys(b);
    if (mismatch) {
        assert(!ka && !kb);
    } else {
        assert(ka && kb && !memcmp(ka, kb, sizeof(*ka)));
        assert(cedar_sae_confirm(a, bc + 6, len - 6));
        bc[12] ^= 1;
        assert(!cedar_sae_confirm(a, bc + 6, len - 6));
        assert(cedar_sae_write(b, 2, bc, sizeof(bc)) == len);
        assert(cedar_sae_confirm(a, bc + 6, len - 6));
    }
    cedar_sae_destroy(a);
    cedar_sae_destroy(b);
}

static void token(bool h2e)
{
    cedar_sae_t *s = begin(false, h2e, false);
    uint8_t old[CEDAR_SAE_MAX_BODY], new[CEDAR_SAE_MAX_BODY];
    const uint8_t container[37] = {19, 0, 255, 33, 93, 7, 1};
    size_t len = cedar_sae_write(s, 1, old, sizeof(old));
    size_t size = h2e ? 37 : 34;
    assert(!cedar_sae_token(s, container, 2));
    if (h2e) {
        assert(!cedar_sae_token(s, container, size - 1));
    }
    assert(cedar_sae_token(s, container, size));
    assert(cedar_sae_write(s, 1, new, sizeof(new)) == len + size - 2);
    assert(!memcmp(old, new, 8));
    assert(!memcmp(container + 2, new + (h2e ? len : 8), size - 2));
    assert(!memcmp(old + 8, new + (h2e ? 8 : 40), len - 8));
    cedar_sae_destroy(s);
}

int main(void)
{
    assert(!cedar_sae_start(alice, bob, ssid, sizeof(ssid) - 1, phrase, 0, true));
    assert(!cedar_sae_start(alice, bob, ssid, sizeof(ssid) - 1, phrase, 64, true));
    assert(!cedar_sae_start(alice, alice, ssid, sizeof(ssid) - 1, phrase, 8, false));
    for (unsigned h2e = 0; h2e < 2; ++h2e) {
        exchange(h2e, false);
        exchange(h2e, true);
        token(h2e);
        puts(h2e ? "PASS  SAE hash-to-element, confirmation, retries and token container" :
                   "PASS  SAE hunting-and-pecking, confirmation, retries and anti-clogging token");
    }
    return 0;
}
