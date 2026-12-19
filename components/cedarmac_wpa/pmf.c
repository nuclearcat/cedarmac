// SPDX-License-Identifier: MIT
#include "includes.h"
#include "common.h"
#include "pmf.h"

void sa_query_start(sa_query_t *q, int64_t now)
{
    if (!q->until_ms) {
        *q = (sa_query_t){.until_ms = now + SA_QUERY_MS, .next_ms = now};
    }
}

bool sa_query_request(sa_query_t *q, int64_t now, uint8_t body[4])
{
    if (!q->until_ms || now >= q->until_ms || now < q->next_ms ||
        q->count == ARRAY_SIZE(q->tokens)) {
        return false;
    }
    q->next_ms = now + SA_RETRY_MS;
    if (os_get_random(body + 2, 2)) {
        return false;
    }
    memcpy(q->tokens[q->count++], body + 2, 2);
    body[0] = SA_QUERY;
    body[1] = 0;
    return true;
}

bool sa_query_reply(sa_query_t *q, int64_t now, const uint8_t *body, size_t len,
                    uint8_t reply[4])
{
    if (len != 4 || body[0] != SA_QUERY) {
        return false;
    }
    if (body[1] == 0) {
        reply[0] = SA_QUERY;
        reply[1] = 1;
        memcpy(reply + 2, body + 2, 2);
        return true;
    }
    if (body[1] == 1 && now < q->until_ms) {
        for (unsigned i = 0; i < q->count; ++i) {
            if (!memcmp(q->tokens[i], body + 2, 2)) {
                *q = (sa_query_t){0};
                break;
            }
        }
    }
    return false;
}
