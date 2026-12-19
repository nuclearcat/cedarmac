// SPDX-License-Identifier: MIT
#include "idf_vendor.h"
#include "idf_driver.h"
#include "dot11.h"
#include <stdlib.h>

enum {
    KINDS = WIFI_VND_IE_TYPE_ASSOC_RESP + 1,
    SLOTS = WIFI_VND_IE_ID_1 + 1,
    REASSOC_REQ = 0x20,
    REASSOC_RESP = 0x30,
};
_Static_assert(sizeof(vendor_ie_data_t) == 6 && _Alignof(vendor_ie_data_t) == 1,
               "Vendor elements start at arbitrary byte offsets");

static vendor_ie_data_t *slots[KINDS][SLOTS];
static idf_vendor_hook_t watch;

esp_err_t idf_vendor_set(const idf_vendor_request_t *r)
{
    if ((unsigned)r->type >= KINDS || (unsigned)r->index >= SLOTS) {
        return ESP_ERR_INVALID_ARG;
    }
    vendor_ie_data_t **slot = &slots[r->type][r->index];
    if (!r->enable) {
        free(*slot);
        *slot = NULL;
        return ESP_OK;
    }
    const vendor_ie_data_t *ie = r->data;
    if (!ie || *slot || ie->element_id != WIFI_VENDOR_IE_ELEMENT_ID || ie->length < 4) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t n = 2 + ie->length;
    *slot = malloc(n);
    if (!*slot) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(*slot, ie, n);
    return ESP_OK;
}

void idf_vendor_watch(const idf_vendor_hook_t *hook)
{
    watch = hook->callback ? *hook : (idf_vendor_hook_t){0};
}

void idf_vendor_clear(void)
{
    watch = (idf_vendor_hook_t){0};
    for (unsigned type = 0; type < KINDS; ++type) {
        for (unsigned i = 0; i < SLOTS; ++i) {
            free(slots[type][i]);
            slots[type][i] = NULL;
        }
    }
}

// The fixed fields precede the first tagged element. A reassociation
// request also includes the address of the previous AP.
static unsigned layout(uint8_t subtype, wifi_vendor_ie_type_t *type)
{
    switch (subtype) {
    case FC_BEACON:     *type = WIFI_VND_IE_TYPE_BEACON;     return HEADER + 12;
    case FC_PROBE_REQ:  *type = WIFI_VND_IE_TYPE_PROBE_REQ;  return HEADER;
    case FC_PROBE_RESP: *type = WIFI_VND_IE_TYPE_PROBE_RESP; return HEADER + 12;
    case FC_ASSOC_REQ:  *type = WIFI_VND_IE_TYPE_ASSOC_REQ;  return HEADER + 4;
    case REASSOC_REQ:   *type = WIFI_VND_IE_TYPE_ASSOC_REQ;  return HEADER + 10;
    case FC_ASSOC_RESP:
    case REASSOC_RESP:  *type = WIFI_VND_IE_TYPE_ASSOC_RESP; return HEADER + 6;
    default: return 0;
    }
}

size_t idf_vendor_append(uint8_t *frame, size_t n, size_t capacity)
{
    if (!frame || n < HEADER + STA_FCS || n > capacity) {
        return 0;
    }
    wifi_vendor_ie_type_t type;
    unsigned fixed = layout(frame[0], &type);
    if (!fixed) {
        return n;
    }
    if (n < fixed + STA_FCS) {
        return 0;
    }
    size_t extra = 0;
    for (unsigned i = 0; i < SLOTS; ++i) {
        const vendor_ie_data_t *ie = slots[type][i];
        if (ie) {
            extra += 2 + ie->length;
        }
    }
    if (extra > capacity - n) {
        return 0;
    }
    if (!extra) {
        return n;
    }
    uint8_t *end = frame + n - STA_FCS;
    for (unsigned i = 0; i < SLOTS; ++i) {
        const vendor_ie_data_t *ie = slots[type][i];
        if (ie) {
            memcpy(end, ie, 2 + ie->length);
            end += 2 + ie->length;
        }
    }
    return dot11_end(frame, end);
}

static bool addressed(const uint8_t *f, unsigned interfaces, wifi_vendor_ie_type_t type)
{
    const uint8_t *ap = idf.mac[WIFI_IF_AP], *sta = idf.mac[WIFI_IF_STA];
    if (!idf_unicast(f + TA) || same(f + TA, ap) || same(f + TA, sta)) {
        return false;
    }
    if (type == WIFI_VND_IE_TYPE_PROBE_REQ) {
        // Wildcard probes can match the station filter first in APSTA.
        return idf_ap() && (interfaces & 3) && (is_broadcast(f + RA) || same(f + RA, ap)) &&
               (is_broadcast(f + ADDR3) || same(f + ADDR3, ap));
    }
    if (type == WIFI_VND_IE_TYPE_ASSOC_REQ) {
        return idf_ap() && (interfaces & 2) && same(f + RA, ap) && same(f + ADDR3, ap);
    }
    return idf_station() && (interfaces & 1) && same(f + TA, f + ADDR3) &&
           (type == WIFI_VND_IE_TYPE_BEACON ? is_broadcast(f + RA) : same(f + RA, sta));
}

void idf_vendor_receive(const uint8_t *f, size_t n, unsigned interfaces, int rssi)
{
    if (!watch.callback || !f || n < HEADER || (f[SEQUENCE] & 15) ||
        (f[1] & (TO_DS | FROM_DS | MORE_FRAG | PROTECTED | ORDER))) {
        return;
    }
    wifi_vendor_ie_type_t type;
    unsigned start = layout(f[0], &type);
    if (!start || n < start || !addressed(f, interfaces, type)) {
        return;
    }
    // Validate the entire list before delivering any of its elements.
    for (size_t p = start; p < n; ) {
        if (n - p < 2 || f[p + 1] > n - p - 2) {
            return;
        }
        p += 2 + f[p + 1];
    }
    for (size_t p = start; p < n; p += 2 + f[p + 1]) {
        if (f[p] == WIFI_VENDOR_IE_ELEMENT_ID && f[p + 1] >= 4) {
            watch.callback(watch.context, type, f + TA, (const vendor_ie_data_t *)(f + p), rssi);
        }
    }
}
