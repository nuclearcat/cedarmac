// SPDX-License-Identifier: MIT
#include "idf_driver.h"
#include "dot11.h"
#include "wifi_rate_check.h"
#include <assert.h>
#include <stdio.h>

idf_runtime_t idf;
static const uint8_t peer[6] = {2, 1, 2, 3, 4, 5};
static const uint8_t small[] = {221, 4, 2, 0, 1, 42};
static uint8_t large[257] = {221, 255, 2, 0, 1, 43};
static unsigned seen;
static wifi_vendor_ie_type_t expected;

static esp_err_t set(bool enable, wifi_vendor_ie_type_t type, wifi_vendor_ie_id_t index,
                     const uint8_t *data)
{
    return idf_vendor_set(&(idf_vendor_request_t){
        .enable = enable, .type = type, .index = index, .data = data,
    });
}

static void receive(void *ctx, wifi_vendor_ie_type_t type, const uint8_t *addr,
                    const vendor_ie_data_t *ie, int rssi)
{
    assert(ctx == &seen && type == expected && same(addr, peer) && rssi == -43);
    assert(seen < 2);
    const uint8_t *data = seen ? large : small;
    assert(ie->length == data[1] && !memcmp(ie, data, 2 + data[1]));
    ++seen;
}

static void exercise(uint8_t subtype, wifi_vendor_ie_type_t type, size_t fixed)
{
    uint8_t storage[STA_MAX_TX + 1] = {0}, *f = storage + 1;
    expected = type;
    bool request = type == WIFI_VND_IE_TYPE_PROBE_REQ || type == WIFI_VND_IE_TYPE_ASSOC_REQ;
    unsigned iface = request ? 2 : 1;
    f[0] = subtype;
    memcpy(f + TA, peer, 6);
    memcpy(f + RA, idf.mac[request ? WIFI_IF_AP : WIFI_IF_STA], 6);
    memcpy(f + ADDR3, request ? idf.mac[WIFI_IF_AP] : peer, 6);
    if (subtype == FC_BEACON || subtype == FC_PROBE_REQ) {
        memset(f + RA, 255, 6);
        if (subtype == FC_PROBE_REQ) {
            memset(f + ADDR3, 255, 6);
        }
    }
    // An unrelated element and a short vendor field precede the test slots.
    const uint8_t prefix[] = {1, 1, 2, 221, 2, 3, 4};
    memcpy(f + fixed, prefix, sizeof(prefix));
    size_t base = fixed + sizeof(prefix) + STA_FCS;
    size_t total = base + sizeof(small) + sizeof(large);
    uint8_t copy[sizeof(large)];
    memcpy(copy, large, sizeof(copy));
    assert(set(true, type, 1, copy) == ESP_OK);
    memset(copy, 0, sizeof(copy));
    assert(set(true, type, 0, small) == ESP_OK);
    assert(set(true, type, 0, small) == ESP_ERR_INVALID_ARG);
    assert(set(true, type, 0, large) == ESP_ERR_INVALID_ARG);
    assert(!idf_vendor_append(f, fixed + STA_FCS - 1, total));
    assert(!idf_vendor_append(f, base, total - 1));
    assert(!memcmp(f + base - STA_FCS, (uint8_t[STA_FCS]){0}, STA_FCS));
    f[total] = 123;
    assert(idf_vendor_append(f, base, total) == total && f[total] == 123);
    size_t end = total - STA_FCS;
    assert(!memcmp(f + fixed, prefix, sizeof(prefix)));
    assert(!memcmp(f + end, (uint8_t[STA_FCS]){0}, STA_FCS));
    seen = 0;
    // A complete first element followed by a truncated second element
    // must not deliver a partial report.
    for (size_t n = 0; n < end; ++n) {
        if (n != end - sizeof(large)) {
            idf_vendor_receive(f, n, iface, -43);
        }
    }
    idf_vendor_receive(f, end + 1, iface, -43);
    idf_vendor_receive(f, end, 0, -43);
    f[RA] ^= 2;
    idf_vendor_receive(f, end, iface, -43);
    f[RA] ^= 2;
    f[TA] |= 1;
    idf_vendor_receive(f, end, iface, -43);
    f[TA] &= ~1;
    f[SEQUENCE] = 1;
    idf_vendor_receive(f, end, iface, -43);
    f[SEQUENCE] = 0;
    for (unsigned i = 0; i < 256; ++i) {
        if (i & (TO_DS | FROM_DS | MORE_FRAG | PROTECTED | ORDER)) {
            f[1] = i;
            idf_vendor_receive(f, end, iface, -43);
        }
    }
    f[1] = 0;
    idf.mode = request ? WIFI_MODE_STA : WIFI_MODE_AP;
    idf_vendor_receive(f, end, iface, -43);
    idf.mode = WIFI_MODE_APSTA;
    assert(!seen);
    idf_vendor_receive(f, end, 3, -43);
    assert(seen == 2);
    if (subtype == FC_PROBE_REQ) {
        seen = 0;
        idf_vendor_receive(f, end, 1, -43);
        assert(seen == 2);
    }
    assert(set(false, type, 1, NULL) == ESP_OK);
    assert(idf_vendor_append(f, base, total) == base + sizeof(small));
    assert(set(false, type, 0, large) == ESP_OK);
    assert(idf_vendor_append(f, base, total) == base);

    // Check the paired rate observer for every management subtype.
    const uint8_t tagged[] = {1, 2, 0x82, 0x96, 50, 2, 0x8c, 108,
                              221, 8, 2, 0, 1, 0x40, 0xce, 5, type, 0};
    memcpy(f + fixed, tagged, sizeof(tagged));
    end = fixed + sizeof(tagged);
    test_rates_t rates;
    for (size_t n = 0; n < end; ++n) {
        assert(!test_rates(f, n, 5, &rates));
    }
    if (subtype == 0x20 || subtype == 0x30) {
        // Reassociation frames cannot satisfy a fresh join check.
        assert(!test_rates(f, end, 5, &rates));
        return;
    }
    assert(!test_rates(f, end, 4, &rates) && !test_rates(f, end + 1, 5, &rates));
    assert(test_rates(f, end, 5, &rates) && rates.kind == type && rates.legacy && rates.ofdm);
    f[fixed] = 10;
    assert(test_rates(f, end, 5, &rates) && !rates.legacy && rates.ofdm);
    f[fixed] = 1;
    f[fixed + 4] = 10;
    assert(test_rates(f, end, 5, &rates) && rates.legacy && !rates.ofdm);
    f[fixed + 1] = 9;
    assert(!test_rates(f, end, 5, &rates));
    f[fixed + 1] = 2;
    f[SEQUENCE] |= 1;
    assert(!test_rates(f, end, 5, &rates));
    f[SEQUENCE] &= ~1;
    f[1] = PROTECTED;
    assert(!test_rates(f, end, 5, &rates));
}

int main(void)
{
    idf.mode = WIFI_MODE_APSTA;
    idf.mac[0][0] = idf.mac[1][0] = 2;
    idf.mac[1][5] = 1;
    for (size_t i = 6; i < sizeof(large); ++i) {
        large[i] = i;
    }
    assert(set(true, 0, 0, NULL) == ESP_ERR_INVALID_ARG);
    assert(set(true, 0, 0, (uint8_t[]){220, 4}) == ESP_ERR_INVALID_ARG);
    assert(set(true, 0, 0, (uint8_t[]){221, 3}) == ESP_ERR_INVALID_ARG);
    assert(set(true, 0, -1, small) == ESP_ERR_INVALID_ARG);
    assert(set(true, 0, 2, small) == ESP_ERR_INVALID_ARG);
    assert(set(true, -1, 0, small) == ESP_ERR_INVALID_ARG);
    assert(set(false, 5, 0, NULL) == ESP_ERR_INVALID_ARG);
    idf_vendor_watch(&(idf_vendor_hook_t){receive, &seen});
    exercise(FC_BEACON, WIFI_VND_IE_TYPE_BEACON, 36);
    exercise(FC_PROBE_REQ, WIFI_VND_IE_TYPE_PROBE_REQ, 24);
    exercise(FC_PROBE_RESP, WIFI_VND_IE_TYPE_PROBE_RESP, 36);
    exercise(FC_ASSOC_REQ, WIFI_VND_IE_TYPE_ASSOC_REQ, 28);
    exercise(FC_ASSOC_RESP, WIFI_VND_IE_TYPE_ASSOC_RESP, 30);
    exercise(0x20, WIFI_VND_IE_TYPE_ASSOC_REQ, 34);
    exercise(0x30, WIFI_VND_IE_TYPE_ASSOC_RESP, 30);
    puts("PASS  Vendor elements use two owned slots per frame type and exact TX bounds");
    uint8_t f[64] = {FC_ACTION};
    assert(idf_vendor_append(f, 32, sizeof(f)) == 32);
    assert(!idf_vendor_append(f, sizeof(f) + 1, sizeof(f)));
    assert(!idf_vendor_append(NULL, 32, sizeof(f)));
    idf_vendor_clear();
    puts("PASS  Vendor callback filters addresses, fragments and every truncated element");
}
