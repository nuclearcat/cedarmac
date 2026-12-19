// SPDX-License-Identifier: MIT
#include <stddef.h>
#include "mbedtls/bignum.h"

// The SDK adapter allocates this coefficient while upstream hostap
// borrows it. Its only use is during a single group-19 PT derivation.
struct crypto_ec;
struct crypto_bignum;
extern struct crypto_bignum *cedar_ec_new_a(struct crypto_ec *ec);
extern void crypto_bignum_deinit(struct crypto_bignum *n, int clear);
extern int cedar_ec_exp(const struct crypto_bignum *a, const struct crypto_bignum *b,
                        const struct crypto_bignum *mod, struct crypto_bignum *out);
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

// Upstream SAE reuses the exponent as the destination during H2E.
// mbedtls_mpi_exp_mod requires an output distinct from E and N.
int crypto_bignum_exptmod(const struct crypto_bignum *a, const struct crypto_bignum *b,
                          const struct crypto_bignum *mod, struct crypto_bignum *out)
{
    if (out != b && out != mod) {
        return cedar_ec_exp(a, b, mod, out);
    }
    mbedtls_mpi result;
    mbedtls_mpi_init(&result);
    int ret = cedar_ec_exp(a, b, mod, (struct crypto_bignum *)&result);
    if (!ret) {
        mbedtls_mpi_swap((mbedtls_mpi *)out, &result);
    }
    mbedtls_mpi_free(&result);
    return ret;
}
