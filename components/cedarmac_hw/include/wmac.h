// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

// Original ESP32 only. All offsets are in bytes from the Wi-Fi MAC base.
// The caller supplies the register bank so the same C code can run on a host.
typedef struct {
    volatile uint32_t words[0x2068 / 4];
} wmac_t;

#define ESP32_WMAC ((wmac_t *)0x3ff73000u)
#define WMAC_REG(r, offset) ((r)->words[(offset) / 4u])

// Enable channel estimates and optionally receive ACKs on the two
// network interfaces. The monitor owns its own filter bank.
void wmac_csi(wmac_t *mac, bool enabled, bool ack);

enum {
    WMAC_RX_CONTROL = 0x084,
    WMAC_RX_BASE    = 0x088,
    WMAC_RX_NEXT    = 0x08c,
    WMAC_RX_LAST    = 0x090,
    WMAC_IRQ_ENABLE = 0xc40,
    WMAC_IRQ_STATUS = 0xc48,
    WMAC_IRQ_CLEAR  = 0xc4c,
    WMAC_CONTROL    = 0xcb8,
    WMAC_READY      = 0xd24,

    WMAC_RX_REFRESH = 1,
    WMAC_QUIESCE    = 0x17ff,
    WMAC_BUSY       = 0x2000,
    WMAC_IRQ_BB_WATCHDOG = 1u << 11,
    WMAC_IRQ_DMA_FAULT   = (1u << 21) | (1u << 22),
    WMAC_IRQ_MASK   = 0x01e839e0,
    WMAC_NO_NEXT    = 0x3ff00000,
};
#define WMAC_RX_ENABLE (1u << 31)

// Run once after peripheral reset with RX stopped. Install DMA and the
// interrupt handler before unmasking interrupts or starting reception.
void wmac_configure(wmac_t *mac);
// Start the primary AP clock at zero and the second one half a period
// ahead. Only for an idle AP pair before either BSS transmits.
void wmac_pair_tsf(wmac_t *mac, uint32_t half_period_us);
// A NULL peer selects scanning. This updates interface 0 only.
void wmac_filter(wmac_t *mac, const uint8_t station[6], const uint8_t *peer);
// Install the second BSSID/receiver pair or disable it with a NULL address.
void wmac_ap_filter(wmac_t *mac, const uint8_t *ap);
// Monitor bank 3 has no local MAC and never enables an address match.
void wmac_monitor(wmac_t *mac, bool enabled, uint32_t control_types);
// A NULL peer invalidates only the selected receive agreement.
enum { WMAC_STA_BA_SLOTS = 2, WMAC_AP_BA_SLOTS = 3 };
bool wmac_block_ack(wmac_t *mac, unsigned slot, const uint8_t *peer, uint8_t tid, uint16_t start);
bool wmac_ap_block_ack(wmac_t *mac, unsigned iface, unsigned slot, const uint8_t *peer,
                       uint8_t tid, uint16_t start);

// Logical key IDs stay the same in all builds. The first four hardware
// entries are group slots. Simultaneous mode divides them between roles.
enum { WMAC_GROUP_KEYS = 4, WMAC_PAIRWISE_SLOT = WMAC_GROUP_KEYS };
#if defined(CONFIG_CEDARMAC_APSTA) || (defined(CONFIG_CEDARMAC_IDF_API) && !defined(CONFIG_CEDARMAC_STA_ONLY))
enum { WMAC_AP_INTERFACE = 1, WMAC_STA_GROUP_SLOTS = 2 };
#else
enum { WMAC_AP_INTERFACE = 0, WMAC_STA_GROUP_SLOTS = 4 };
#endif
typedef enum { WMAC_TKIP = 2, WMAC_CCMP = 3 } wmac_cipher_t;
// Request intact management frames for software CCMP verification. Set
// before installing the first key. Clearing the role resets this policy.
void wmac_enable_pmf(wmac_t *mac, unsigned iface);
bool wmac_software_mgmt(const wmac_t *mac, unsigned iface);
bool wmac_set_key(wmac_t *mac, unsigned index, const uint8_t peer[6],
                  wmac_cipher_t cipher, const uint8_t temporal[16], uint8_t *next_group);
bool wmac_has_pairwise_key(const wmac_t *mac);
void wmac_clear_keys(wmac_t *mac);

// The radio task alone changes ownership, between complete driver stops.
enum { WMAC_DEFAULT_AP = 4, WMAC_DEFAULT_NOW = 6, WMAC_SHARED_KEYS = WMAC_DEFAULT_AP + WMAC_DEFAULT_NOW };
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
enum { WMAC_AP_CLIENTS = WMAC_SHARED_KEYS, WMAC_NOW_KEYS = WMAC_SHARED_KEYS };
bool wmac_partition_keys(unsigned now);
unsigned wmac_now_capacity(void);
#else
enum { WMAC_AP_CLIENTS = WMAC_DEFAULT_AP, WMAC_NOW_KEYS = WMAC_DEFAULT_NOW };
static inline unsigned wmac_now_capacity(void) { return WMAC_DEFAULT_NOW; }
#endif
static inline unsigned wmac_ap_capacity(void) { return WMAC_SHARED_KEYS - wmac_now_capacity(); }

// AP group key IDs 1/2 and one pairwise slot per AID. Only the TX
// descriptor needs the physical index, all other callers use logical slots.
enum { WMAC_AP_SLOTS = WMAC_GROUP_KEYS + WMAC_AP_CLIENTS };
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
// While stopped, reserve IF0 and its station PTK for the second BSS.
// Additional clients take the last entries of the AP pool. Zero releases IF0.
bool wmac_partition_aps(unsigned virtual_clients);
#endif
unsigned wmac_bss_capacity(unsigned iface);
unsigned wmac_ap_index(unsigned iface, unsigned slot);
bool wmac_set_ap_key(wmac_t *mac, unsigned iface, unsigned slot, const uint8_t peer[6], const uint8_t tk[16]);
bool wmac_ap_key_enabled(const wmac_t *mac, unsigned iface, unsigned slot);
void wmac_remove_ap_key(wmac_t *mac, unsigned iface, unsigned slot);
void wmac_clear_ap_keys(wmac_t *mac, unsigned iface);

// The clear sentinel stays outside the largest possible allocation.
enum { WMAC_NOW_CLEAR = WMAC_NOW_KEYS };
unsigned wmac_now_index(unsigned slot);
bool wmac_set_now_key(wmac_t *mac, unsigned iface, unsigned slot,
                      const uint8_t peer[6], const uint8_t lmk[16]);
bool wmac_now_key_matches(const wmac_t *mac, unsigned iface, unsigned slot, const uint8_t peer[6]);
void wmac_remove_now_key(wmac_t *mac, unsigned slot);
