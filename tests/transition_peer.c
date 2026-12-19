// SPDX-License-Identifier: MIT
// Test-only linker wrappers for the AP board in the ft-btm case.
// The station sees the next BSSID before it answers the serving AP.
// Only one BSSID accepts clients or serves traffic at a time.
#include "../components/cedarmac/softap.h"
#include "transition_peer.h"
#include <stdatomic.h>

softap_t *__real_softap_create(const softap_config_t *);
void __real_softap_destroy(softap_t *);
size_t __real_softap_next_tx(softap_t *, int64_t, uint8_t *, softap_tx_t *);

static softap_t *next_bss;
static atomic_bool prepare, advertise;

void pair_prepare_bss(bool enabled)
{
    prepare = enabled;
    advertise = false;
}

void pair_advertise_bss(void)
{
    advertise = true;
}

softap_t *__wrap_softap_create(const softap_config_t *profile)
{
    if (atomic_exchange(&prepare, false)) {
        if (!profile->pmk || !profile->mobility_domain || profile->max_clients != 1) {
            return NULL;
        }
        softap_config_t staged = *profile;
        alternate(staged.mac);
        staged.event = NULL;
        staged.on_probe = NULL;
        staged.deliver = NULL;
        next_bss = __real_softap_create(&staged);
        if (!next_bss) {
            return NULL;
        }
    }
    // Install the serving AP's group keys last. The second BSS only
    // generates beacons and receives no client frames.
    softap_t *current = __real_softap_create(profile);
    if (!current && next_bss) {
        __real_softap_destroy(next_bss);
        next_bss = NULL;
    }
    return current;
}

void __wrap_softap_destroy(softap_t *current)
{
    __real_softap_destroy(current);
    if (next_bss) {
        __real_softap_destroy(next_bss);
        next_bss = NULL;
    }
    advertise = false;
}

size_t __wrap_softap_next_tx(softap_t *current, int64_t now, uint8_t *frame, softap_tx_t *meta)
{
    size_t n = __real_softap_next_tx(current, now, frame, meta);
    if (!n && next_bss && advertise) {
        n = __real_softap_next_tx(next_bss, now, frame, meta);
        meta->epoch = softap_epoch(current);
    }
    return n;
}
