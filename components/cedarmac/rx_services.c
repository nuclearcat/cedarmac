// SPDX-License-Identifier: MIT
#include "rx_services.h"
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
#include "smartconfig.h"
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
#include "idf_offchannel.h"
#include "rx_dma.h"
#include "rx_info.h"
#endif
#ifdef CONFIG_CEDARMAC_CSI
#include "csi.h"
#endif
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
#include "promiscuous.h"
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
#include "now_radio.h"
#endif

void rx_services_init(void (*notify)(void))
{
#ifdef CONFIG_CEDARMAC_CSI
    csi_init(notify);
#endif
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
    promiscuous_init(notify);
#endif
}

void rx_services_radio(void (*notify)(void))
{
#ifdef CONFIG_CEDARMAC_CSI
    csi_radio(notify);
#endif
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
    promiscuous_radio(notify);
#endif
}

void rx_services_deinit(void)
{
#ifdef CONFIG_CEDARMAC_CSI
    csi_deinit();
#endif
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
    promiscuous_deinit();
#endif
}

bool rx_services_active(void)
{
#ifdef CONFIG_CEDARMAC_CSI
    if (csi_enabled()) {
        return true;
    }
#endif
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
    if (promiscuous_enabled()) {
        return true;
    }
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
    if (now_continuous()) {
        return true;
    }
#endif
    return false;
}

void rx_services_sync(wmac_t *mac)
{
#ifdef CONFIG_CEDARMAC_CSI
    csi_sync(mac);
#endif
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
    promiscuous_sync(mac);
#endif
}

void rx_services_read(uint8_t **bytes, size_t *len, uint8_t channel, uint8_t secondary)
{
#ifdef CONFIG_CEDARMAC_CSI
    csi_receive(bytes, len, channel, secondary);
#endif
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
    sc_receive(*bytes, *len, channel);
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    // A foreign broadcast can arrive only through the monitor bank.
    // Decode it once here, without passing it to the station or AP.
    const uint8_t *b = *bytes;
    if (idf_visit_busy() && b && *len >= RX_PREFIX + 8 && (b[3] & 0xb0) &&
        !(b[7] & 8) && b[RX_PREFIX + 4] == 0xd0) {
        rx_layout_t layout;
        if (rx_layout(b, *len, &layout) && !layout.stripped) {
            unsigned n = rx_wire_length(b + RX_PREFIX);
            idf_visit_rx(b + RX_PREFIX + 4, n - 4, channel);
        }
    }
#endif
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
    promiscuous_receive(*bytes, *len, channel, secondary);
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
    now_radio_receive(*bytes, *len, channel, secondary);
#endif
}
