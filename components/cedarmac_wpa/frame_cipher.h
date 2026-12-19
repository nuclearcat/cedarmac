// SPDX-License-Identifier: MIT
#pragma once
#include "includes.h"
#include "common.h"
#include "common/defs.h"
#include "personal.h"

enum { MAX_LLC = 1508 };
struct temporal_key {
    enum wpa_alg alg;
    uint8_t material[32];
    uint64_t tx_pn, rx_pn[18]; // 16 traffic IDs, non-QoS data, robust management
};

struct integrity_key {
    uint8_t key[16];
    uint64_t ipn;
    bool valid;
};

// The upstream CCM routines use separate, aligned buffers and may write a
// complete last AES block. An AP shares one workspace across all peers.
struct cipher_buffer {
    _Alignas(4) uint8_t plain[CEDARMAC_MAX_AMSDU + 16];
    _Alignas(4) uint8_t crypt[CEDARMAC_MAX_AMSDU + 16];
};

size_t ccmp_encrypt(struct cipher_buffer *work, struct temporal_key *key, unsigned key_id,
                    uint8_t *frame, size_t hdr, size_t len, size_t capacity);
const uint8_t *ccmp_decrypt(struct cipher_buffer *work, struct temporal_key *key,
                            const uint8_t *frame, size_t hdr, size_t *length,
                            size_t stripped, bool commit);

// Management frame lengths exclude the FCS. The caller validates all addresses.
const uint8_t *ccmp_open_mgmt(struct cipher_buffer *work, struct temporal_key *key,
                              const uint8_t *frame, size_t *length, size_t stripped);
bool bip_install(struct integrity_key keys[2], int id, const uint8_t *key, size_t len,
                 const uint8_t *seq, size_t slen);
bool bip_verify(struct integrity_key keys[2], const uint8_t *frame, size_t *length);
