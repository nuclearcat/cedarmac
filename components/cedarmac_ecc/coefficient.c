// SPDX-License-Identifier: MIT
#include <stddef.h>

// The SDK adapter allocates this coefficient while upstream hostap
// borrows it. Its only use is during a single group-19 PT derivation.
struct crypto_ec;
struct crypto_bignum;
extern struct crypto_bignum *cedar_ec_new_a(struct crypto_ec *ec);
extern void crypto_bignum_deinit(struct crypto_bignum *n, int clear);
static _Thread_local struct crypto_bignum *coefficient;

const struct crypto_bignum *crypto_ec_get_a(struct crypto_ec *ec)
{
    if (!coefficient) {
        coefficient = cedar_ec_new_a(ec);
    }
    return coefficient;
}

void cedar_ec_release(void)
{
    if (coefficient) {
        crypto_bignum_deinit(coefficient, 0);
        coefficient = NULL;
    }
}
