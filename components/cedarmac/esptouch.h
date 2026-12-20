// SPDX-License-Identifier: MIT
#pragma once

#include "sdkconfig.h"
#include "esp_smartconfig.h"

enum { TOUCH_MIN_OVERHEAD = 60, TOUCH_MAX_OVERHEAD = 112 };

// Private state of a single, application-initiated provisioning session.
// Track the phone's uplink and the AP's copy separately during discovery.
typedef struct {
    uint8_t phone[6], ap[6];
    uint16_t sequence, first;
    uint8_t matched, blocks;
} touch_guide_t;

typedef struct {
    uint8_t data[9 + 64 + 32];
    uint8_t present[14];
    uint8_t high, index, step;
} touch_v1_t;

// Each field is padded separately. A 32-byte SSID uses seven binary
// blocks (35 bytes) or six text blocks (36 bytes). The widest layout
// and the layout with the most blocks are different.
enum {
    TOUCH_V2_BLOCKS = 29 + 4 + 7, // ciphertext, IV and binary SSID
    TOUCH_V2_BYTES = 145 + 20 + 36,
    TOUCH_RESERVED = 64,
};

typedef struct {
    uint8_t offset, width, count;
} touch_field_t;

typedef struct {
    uint8_t header[6], symbols[8], planes, sequence;
    bool valid;
    touch_field_t fields[3];
    uint64_t present;
    uint8_t data[TOUCH_V2_BYTES], reserved[TOUCH_RESERVED];
} touch_v2_t;

#ifdef CONFIG_CEDARMAC_AIRKISS
typedef struct {
    uint32_t present;
    uint8_t data[64 + 1 + 32]; // Password, setup token and SSID.
    uint8_t total, password, ssid_crc;
    uint8_t field[4], next;
    uint8_t block[5], check, pending;
    bool ready;
} airkiss_t;
#endif

typedef struct {
    touch_guide_t guides[2];
    uint8_t direction, overhead;
    smartconfig_type_t type; // Requested mode until lock, then the selected sender.
    const uint8_t *key;
    union {
        touch_v2_t v2;
#ifdef CONFIG_CEDARMAC_AIRKISS
        // V1 and AirKiss can compete during discovery. Only the winner
        // assembles a message, and together they fit in the v2 space.
        struct {
            touch_guide_t air_guides[2];
            union {
                touch_v1_t v1;
                airkiss_t airkiss;
            };
        };
#else
        touch_v1_t v1;
#endif
    };
    smartconfig_event_got_ssid_pswd_t event;
} esptouch_t;

typedef enum {
    TOUCH_IGNORE, TOUCH_HINT, TOUCH_LOCK, TOUCH_PROGRESS, TOUCH_COMPLETE,
} touch_result_t;

// The caller supplies a validated MAC header and the original MPDU size.
// Provisioning never reads the frame payload.
touch_result_t esptouch_rx(esptouch_t *s, const uint8_t *header, unsigned wire);
uint8_t esptouch_crc(const uint8_t *data, unsigned n);
touch_result_t esptouch_v2(esptouch_t *s, unsigned length, const touch_guide_t *g);
#ifdef CONFIG_CEDARMAC_AIRKISS
touch_result_t airkiss_guide(touch_guide_t *g, unsigned wire);
touch_result_t airkiss_data(esptouch_t *s, unsigned length);
#endif
