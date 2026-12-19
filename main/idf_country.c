// SPDX-License-Identifier: MIT
#include "idf_country.h"
#include "station.h"
#include <string.h>

static bool world(const char *cc)
{
    return cc[0] == '0' && cc[1] == '1';
}

static char environment(char c)
{
    return c == 'I' || c == 'O' || c == 'X' ? c : ' ';
}

static bool letters(const char *code)
{
    return code[0] >= 'A' && code[0] <= 'Z' && code[1] >= 'A' && code[1] <= 'Z';
}

// Public data structures, compiled from ESP-IDF's regulatory source.
// The table ends in a two-byte sentinel. The SDK may add more regions.
extern const wifi_regdomain_t regdomain_table[];
extern const wifi_regulatory_t regulatory_data[];

static const wifi_regulatory_t *rules(const char *code)
{
    if (!code || (!letters(code) && !world(code))) {
        return NULL;
    }
    for (const wifi_regdomain_t *r = regdomain_table; r->cn[0] != '#'; ++r) {
        if (!memcmp(code, r->cn, 2)) {
            return regulatory_data + r->regulatory_type;
        }
    }
    return NULL;
}

bool idf_country_code(const char *code, bool automatic, wifi_country_t *out)
{
    const wifi_regulatory_t *table = rules(code);
    if (!table || !table->n_reg_rules) {
        return false;
    }
    const wifi_reg_rule_t *r = table->reg_rules;
    wifi_country_t c = {
        .cc = {code[0], code[1], environment(code[2])},
        .schan = r->start_channel, .max_tx_power = r->max_eirp,
        .policy = automatic ? WIFI_COUNTRY_POLICY_AUTO : WIFI_COUNTRY_POLICY_MANUAL,
    };
    for (unsigned i = 0; i < table->n_reg_rules; ++i, ++r) {
        if (r->is_dfs || r->start_channel != c.schan + c.nchan ||
            r->end_channel < r->start_channel || r->end_channel > 14) {
            break;
        }
        c.nchan += r->end_channel - r->start_channel + 1;
        if (r->max_eirp < c.max_tx_power) {
            c.max_tx_power = r->max_eirp;
        }
    }
    if (!idf_country_channels(&c)) {
        return false;
    }
    *out = c;
    return true;
}

bool idf_country_config(const wifi_country_t *input, wifi_country_t *out)
{
    wifi_country_t c;
    if (!input || (unsigned)input->policy > WIFI_COUNTRY_POLICY_MANUAL ||
        !idf_country_code(input->cc, input->policy == WIFI_COUNTRY_POLICY_AUTO, &c) ||
        !idf_country_channels(input) || input->schan < c.schan ||
        input->schan + input->nchan > c.schan + c.nchan) {
        return false;
    }
    // The power field is read-only. A custom range may narrow a domain.
    c.schan = input->schan;
    c.nchan = input->nchan;
    *out = c;
    return true;
}

bool idf_country_ht40(const wifi_country_t *c)
{
    const wifi_regulatory_t *table = rules(c->cc);
    return table && table->reg_rules[0].max_bandwidth >= 2;
}

uint16_t idf_country_channels(const wifi_country_t *c)
{
    // This PHY path has no channel 14 (DSSS-only) mode.
    if (!c->schan || c->schan > STA_MAX_CHANNEL || !c->nchan || c->schan + c->nchan > 15) {
        return 0;
    }
    unsigned mask = ((1u << c->nchan) - 1u) << c->schan;
    return mask & ((1u << (STA_MAX_CHANNEL + 1)) - 1u);
}

// Interpret only the 2.4 GHz subband covering this AP. Other bands and
// operating-class triplets cannot add channels to a station's plan.
bool idf_country_record(const uint8_t *body, size_t len, uint8_t primary, wifi_country_t *out)
{
    if (len < 6 || (len & 1) || (!letters((const char *)body) && !world((const char *)body)) ||
        environment(body[2]) != body[2] || !primary || primary > STA_MAX_CHANNEL) {
        return false;
    }
    wifi_country_t c = {.policy = WIFI_COUNTRY_POLICY_AUTO};
    memcpy(c.cc, body, 3);
    unsigned last = 0;
    for (body += 3, len -= 3; len >= 3; body += 3, len -= 3) {
        unsigned first = body[0], count = body[1];
        if (first > 14) {
            continue;
        }
        if (first <= last || !count || first + count > 15) {
            return false;
        }
        last = first + count - 1;
        if (primary >= first && primary <= last) {
            c.schan = first;
            c.nchan = count;
            c.max_tx_power = (int8_t)body[2];
        }
    }
    if (!c.nchan || (len && (len != 1 || *body))) {
        return false;
    }
    *out = c;
    return true;
}

wifi_country_t idf_country_effective(const wifi_country_t *local, const wifi_country_t *ap)
{
    wifi_country_t domain;
    if (local->policy == WIFI_COUNTRY_POLICY_MANUAL || !ap || !idf_country_config(ap, &domain) ||
        ap->max_tx_power < 2) {
        return *local;
    }
    // Treat an associated AP's Country IE as an additional restriction.
    // A remote advertisement cannot authorize a new transmit channel.
    wifi_country_t c = domain;
    if (ap->max_tx_power < c.max_tx_power) {
        c.max_tx_power = ap->max_tx_power;
    }
    unsigned end = c.schan + c.nchan;
    if (c.schan < local->schan) {
        c.schan = local->schan;
    }
    if (end > local->schan + local->nchan) {
        end = local->schan + local->nchan;
    }
    if (end <= c.schan) {
        return *local;
    }
    c.nchan = end - c.schan;
    if (c.max_tx_power > local->max_tx_power) {
        c.max_tx_power = local->max_tx_power;
    }
    c.policy = WIFI_COUNTRY_POLICY_AUTO;
    return c;
}
