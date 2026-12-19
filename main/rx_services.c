// SPDX-License-Identifier: MIT
#include "rx_services.h"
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
    if (now_active()) {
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
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
    promiscuous_receive(*bytes, *len, channel, secondary);
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
    now_radio_receive(*bytes, *len, channel, secondary);
#endif
}
