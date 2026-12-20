// SPDX-License-Identifier: MIT
#pragma once

#include "cedarmac_link.h"
#include "rx_window.h"

void link_rx(cedarmac_link_quality_t *link, rx_phy_t phy, int64_t now);
// Count only members with a final disposition. Unacknowledged members
// still in the Block ACK retry mask will be counted when they finish.
void link_tx(cedarmac_link_quality_t *link, uint8_t rate, bool wide, unsigned retries,
             unsigned acked, unsigned failed, int64_t now);
