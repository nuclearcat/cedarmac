// SPDX-License-Identifier: MIT
// Check the supplicant/driver contract locally, with synthetic key slots.
// No socket, wireless frames, credentials or physical key RAM are involved.
#include "private.h"
#include "common/ieee802_11_defs.h"
#include "rsn_supp/wpa_i.h"
#include <assert.h>
#include <stdio.h>

static const uint8_t station[6] = {2, 0, 0, 0, 0, 1};
static const uint8_t ap[6] = {2, 0, 0, 0, 0, 2};
static const uint8_t group[6] = {255, 255, 255, 255, 255, 255};

wmac_t test_mac;
static unsigned programs;
bool __real_wmac_set_key(wmac_t *, unsigned, const uint8_t *, wmac_cipher_t, const uint8_t *, uint8_t *);
bool __wrap_wmac_set_key(wmac_t *mac, unsigned id, const uint8_t *addr, wmac_cipher_t cipher,
                         const uint8_t *key, uint8_t *next)
{
    assert(mac == &test_mac && wmac_software_mgmt(mac, 0));
    ++programs;
    return __real_wmac_set_key(mac, id, addr, cipher, key, next);
}

static bool no_output(void *ctx, const uint8_t *buf, size_t len)
{
    assert(false);
    return false;
}

static void data_slot(personal_t *p, struct temporal_key *slot, unsigned id)
{
    bool pairwise = slot == &p->ptk;
    const uint8_t *addr = pairwise ? ap : group;
    enum key_flag flags = pairwise ? KEY_FLAG_PAIRWISE_RX_TX : KEY_FLAG_GROUP_RX;
    uint8_t material[16] = {1, id, pairwise};
    uint8_t initial[6] = {1};
    for (unsigned generation = 1; generation <= 2; ++generation) {
        unsigned before = programs;
        material[0] = generation;
        assert(!wpa_sm_set_key(p->sm, -1, WPA_ALG_CCMP, addr, id, pairwise,
                               initial, sizeof(initial), material, sizeof(material), flags));
        assert(slot->alg == WPA_ALG_CCMP && !memcmp(slot->material, material, sizeof(material)));
        assert(programs == before + 1 && wmac_has_pairwise_key(&test_mac));
        assert(!slot->tx_pn);
        // Model distinct progress for each TID, non-QoS and management.
        slot->tx_pn = 123;
        for (unsigned i = 0; i < ARRAY_SIZE(slot->rx_pn); ++i) {
            assert(slot->rx_pn[i] == 1);
            slot->rx_pn[i] = 1000 + i;
        }
        assert(!wpa_sm_set_key(p->sm, -1, WPA_ALG_CCMP, addr, id, pairwise,
                               initial, sizeof(initial), material, sizeof(material), flags));
        assert(slot->tx_pn == 123 && programs == before + 1);
        for (unsigned i = 0; i < ARRAY_SIZE(slot->rx_pn); ++i) {
            assert(slot->rx_pn[i] == 1000 + i);
        }
    }
}

static void management_slot(personal_t *p, unsigned id)
{
    struct integrity_key *slot = &p->igtk[id - 4];
    uint8_t material[16] = {1, id};
    uint8_t initial[6] = {7};
    for (unsigned generation = 1; generation <= 2; ++generation) {
        material[0] = generation;
        assert(!wpa_sm_set_key(p->sm, -1, WPA_ALG_BIP_CMAC_128, group, id, 0,
                               initial, sizeof(initial), material, sizeof(material), KEY_FLAG_GROUP_RX));
        assert(slot->valid && slot->ipn == 7 && !memcmp(slot->key, material, sizeof(material)));
        slot->ipn = 1234;
        assert(!wpa_sm_set_key(p->sm, -1, WPA_ALG_BIP_CMAC_128, group, id, 0,
                               initial, sizeof(initial), material, sizeof(material), KEY_FLAG_GROUP_RX));
        assert(slot->ipn == 1234);
    }
}

static void check_cleared(const void *slots, size_t bytes)
{
    const uint8_t *data = slots;
    for (size_t i = 0; i < bytes; ++i) {
        assert(data[i] == 0);
    }
}

static void lifecycle(bool ft)
{
    const uint8_t mdie[] = {54, 3, 0x12, 0x34, 0};
    const uint8_t rsne[] = {48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4,
                            1, 0, 0, 15, 172, ft ? 4 : 2, 192, 0};
    personal_ies_t offer = {.rsn = rsne, .mdie = ft ? mdie : NULL};
    personal_t *p = personal_create(PERSONAL_WPA2, (uint8_t[32]){1}, ft, no_output, NULL);
    assert(p && personal_prepare(p, &offer, station, ap, (const uint8_t *)"test", 4));
    assert(p->pmf && p->ft == ft);
    data_slot(p, &p->ptk, 0);
    for (unsigned id = 0; id < ARRAY_SIZE(p->gtk); ++id) {
        data_slot(p, &p->gtk[id], id);
    }
    unsigned before = programs;
    management_slot(p, 4);
    management_slot(p, 5);
    assert(programs == before);
    assert(p->ptk.tx_pn == 123 && p->igtk[0].ipn == 1234);
    personal_reset(p);
    assert(!p->sm && !wmac_has_pairwise_key(&test_mac) && !wmac_software_mgmt(&test_mac, 0));
    check_cleared(&p->ptk, sizeof(p->ptk));
    check_cleared(p->gtk, sizeof(p->gtk));
    check_cleared(p->igtk, sizeof(p->igtk));
    personal_destroy(p);
}

int main(void)
{
    lifecycle(false);
    lifecycle(true);
    puts("PASS  PSK and FT-PSK callbacks preserve PTK, GTK and IGTK counters and clear slots on reset");
}
