// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { CEDAR_PMF_OFF, CEDAR_PMF_OPTIONAL, CEDAR_PMF_REQUIRED } cedar_pmf_t;
enum { SA_QUERY = 8, SA_QUERY_MS = 1024, SA_RETRY_MS = 205 };

typedef struct {
    int64_t until_ms, next_ms;
    uint8_t count, tokens[5][2];
} sa_query_t;

// Keep a bounded set of outstanding transactions. A delayed response to
// any of this query's requests proves the peer still holds the pairwise key.
void sa_query_start(sa_query_t *q, int64_t now_ms);
bool sa_query_request(sa_query_t *q, int64_t now_ms, uint8_t body[4]);
bool sa_query_reply(sa_query_t *q, int64_t now_ms, const uint8_t *body, size_t len,
                    uint8_t reply[4]);
