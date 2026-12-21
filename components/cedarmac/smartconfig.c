// SPDX-License-Identifier: MIT
// The radio owns discovery, the provisioning window and the transition
// back to ordinary station operation. Only the application applies a profile.
#include "smartconfig.h"
#include "esptouch.h"
#include "esptouch_ack.h"
#include "ie.h"
#include "rx_dma.h"
#include "rx_info.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum { SURVEY, SEARCH, LOCKED, DELIVER, ACK, ACK_STOPPED, FINISHED };
enum { SWEEP_MS = 120, LOCK_MS = 10000, ACK_COUNT = 30 };

typedef struct {
    esptouch_t touch;
    int64_t deadline, expires;
    uint16_t allowed, remaining, seen;
    uint8_t phase, sent, primary, bssid[6];
    bool fast, log, preferred, extended, found, complete, encrypted;
    uint8_t key[16];
    union {
        uint8_t reserved[TOUCH_RESERVED]; // ESPTouch v2 only.
#ifdef CONFIG_CEDARMAC_AIRKISS
        uint8_t air_phone[6];
#endif
    };
    sc_ack_t ack;
} session_t;

static session_t *session;
static smartconfig_type_t protocol;
static bool fast_mode;
static atomic_uint timeout_s = 15;

static void wipe(void *data, size_t n)
{
    volatile uint8_t *p = data;
    while (n--) {
        *p++ = 0;
    }
}

const char *esp_smartconfig_get_version(void)
{
#ifdef CONFIG_CEDARMAC_AIRKISS
    return "CedarMAC ESPTouch v1/v2 and AirKiss";
#else
    return "CedarMAC ESPTouch v1/v2";
#endif
}

esp_err_t esp_esptouch_set_timeout(uint8_t seconds)
{
    if (seconds < 15) {
        return ESP_ERR_INVALID_ARG;
    }
    atomic_store(&timeout_s, seconds);
    return ESP_OK;
}

bool sc_listening(void)
{
    return session && session->phase <= DELIVER;
}

#ifdef CONFIG_CEDARMAC_AIRKISS
bool sc_airkiss_pending(void)
{
    return session && session->phase == ACK && session->ack.type == SC_TYPE_AIRKISS;
}
#endif

static esp_err_t tune(uint8_t channel)
{
    if (channel == idf.current) {
        return ESP_OK;
    }
    esp_err_t err = idf_radio_tune(channel);
    if (err == ESP_OK) {
        idf.current = channel;
    }
    return err;
}

static esp_err_t release_radio(void)
{
    idf_radio_listen(false);
    idf.scanning = false;
    return tune(idf.home);
}

static void cancel_ack(void)
{
#ifdef CONFIG_CEDARMAC_AIRKISS
    if (sc_airkiss_pending()) {
        idf_radio_airkiss_listen(false);
    }
#endif
    sc_ack_cancel();
}

// The decoded event already arms a single reply stream. A matching explicit
// start must neither reset its counter nor redirect it to another phone.
static esp_err_t start_ack(const sc_ack_t *ack)
{
    if (!session || (session->phase != ACK && session->phase != ACK_STOPPED)) {
        return ESP_ERR_INVALID_STATE;
    }
    const sc_ack_t *current = &session->ack;
    if (ack->type != current->type || ack->token != current->token ||
        (ack->type == SC_TYPE_ESPTOUCH && memcmp(ack->phone, current->phone, sizeof(ack->phone)))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (session->phase == ACK_STOPPED) {
        session->sent = 0;
        session->deadline = 0;
        session->phase = ACK;
#ifdef CONFIG_CEDARMAC_AIRKISS
        if (sc_airkiss_pending()) {
            idf_radio_airkiss_listen(true);
        }
#endif
    }
    return ESP_OK;
}

esp_err_t sc_stop(void)
{
    esp_err_t err = ESP_OK;
    if (session) {
        if (sc_listening()) {
            err = release_radio();
        }
        cancel_ack();
        wipe(session, sizeof(*session));
        free(session);
        session = NULL;
    }
    return err;
}

static esp_err_t start(const smartconfig_start_config_t *cfg)
{
    if (session) {
        return ESP_FAIL;
    }
    if (!idf.started) {
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    if (!idf_station()) {
        return ESP_ERR_WIFI_MODE;
    }
    if (!sta_in_channels(idf.channels, idf.home) || idf.connected || idf.connecting ||
        idf.scanning || idf.roaming || idf.ap_target ||
        idf.transmitting || idf_visit_busy() || idf_now_busy() || idf.current != idf.home) {
        return ESP_ERR_WIFI_STATE;
    }
    if (cfg->esp_touch_v2_enable_crypt &&
        (protocol != SC_TYPE_ESPTOUCH_V2 || !cfg->esp_touch_v2_key ||
         strnlen(cfg->esp_touch_v2_key, 16) != 16)) {
        return ESP_ERR_INVALID_ARG;
    }
    session = calloc(1, sizeof(*session));
    if (!session) {
        return ESP_ERR_NO_MEM;
    }
    session->log = cfg->enable_log;
    session->fast = fast_mode;
    session->encrypted = cfg->esp_touch_v2_enable_crypt;
    if (session->encrypted) {
        memcpy(session->key, cfg->esp_touch_v2_key, sizeof(session->key));
    }
    session->allowed = idf_ap() ? 1u << idf.home : idf.channels;
    session->remaining = session->allowed;
    // Reserve the same radio resources as an application scan, without
    // consuming its records, waiter or WIFI_EVENT_SCAN_DONE notification.
    idf.scanning = true;
    idf_radio_listen(true);
    return ESP_OK;
}

esp_err_t sc_command(const idf_command_t *cmd)
{
    switch (cmd->op) {
    case IDF_SC_START:
        return start(cmd->input);
    case IDF_SC_STOP:
        return sc_stop();
    case IDF_SC_ACK_START:
        return start_ack(cmd->input);
    case IDF_SC_ACK_STOP:
        if (session && session->phase == ACK) {
            cancel_ack();
            session->phase = ACK_STOPPED;
        }
        return ESP_OK;
    case IDF_SC_TYPE:
        if (session) {
            return ESP_FAIL;
        }
        if ((unsigned)cmd->value > SC_TYPE_ESPTOUCH_V2) {
            return ESP_ERR_INVALID_ARG;
        }
#ifndef CONFIG_CEDARMAC_AIRKISS
        if (cmd->value == SC_TYPE_ESPTOUCH_AIRKISS || cmd->value == SC_TYPE_AIRKISS) {
            return ESP_ERR_NOT_SUPPORTED;
        }
#endif
        protocol = cmd->value;
        return ESP_OK;
    case IDF_SC_FAST:
        fast_mode = cmd->value;
        return ESP_OK;
    case IDF_SC_RESERVED:
        if (!session || session->phase < ACK || protocol != SC_TYPE_ESPTOUCH_V2) {
            return ESP_FAIL;
        }
        if ((unsigned)cmd->value > sizeof(session->reserved)) {
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(cmd->out, session->reserved, cmd->value);
        return ESP_OK;
    default:
        return ESP_ERR_INVALID_ARG;
    }
}

// A strong AP can be audible one channel away. Use only an unambiguous
// DS Parameter Set or HT Operation from an infrastructure announcement.
static uint8_t primary_channel(const uint8_t *f, unsigned wire)
{
    // The caller checked wire >= 40 (24-byte header, 12 fixed bytes, FCS).
    ie_reader_t ies = {f + 36, wire - 40};
    const uint8_t *ie;
    uint8_t primary = 0;
    bool ds = false, ht = false;
    while ((ie = ie_next(&ies))) {
        if (ie[0] == 3) {
            if (ds || ie[1] != 1) {
                return 0;
            }
            ds = true;
        } else if (ie[0] == 61) {
            if (ht || ie[1] != 22) {
                return 0;
            }
            ht = true;
        } else {
            continue;
        }
        if (!ie[2] || (primary && primary != ie[2])) {
            return 0;
        }
        primary = ie[2];
    }
    return ies.left ? 0 : primary;
}

void sc_receive(const uint8_t *bytes, size_t len, uint8_t channel)
{
    session_t *s = session;
    rx_layout_t layout;
    if (!sc_listening() || s->complete || channel != idf.current ||
        !rx_layout(bytes, len, &layout)) {
        return;
    }
    for (unsigned i = 0; i < layout.count; ++i) {
        const uint8_t *status = bytes + RX_PREFIX + layout.offsets[i];
        unsigned wire = rx_wire_length(status);
        if (status[3] || wire < 40) {
            continue;
        }
        const uint8_t *f = status + 4;
        if ((f[0] == 0x80 || f[0] == 0x50) && !(f[1] & 0xc7) &&
            !memcmp(f + 10, f + 16, 6)) {
            if (s->phase == SURVEY) {
                uint8_t primary = primary_channel(f, wire);
                s->seen |= 1u << (sta_in_channels(s->allowed, primary) ? primary : channel);
            } else if (s->phase == LOCKED && !s->primary && !memcmp(f + 16, s->bssid, 6)) {
                uint8_t primary = primary_channel(f, wire);
                if (sta_in_channels(s->allowed, primary)) {
                    s->primary = primary;
                }
            }
            continue;
        }
        if (s->phase == SURVEY) {
            continue;
        }
        touch_result_t result = esptouch_rx(&s->touch, f, wire);
        if (result == TOUCH_HINT && !s->extended) {
            // Give a candidate preamble one bounded extension per dwell,
            // including the v2 sender's slower 100 ms packet interval.
            s->extended = true;
            s->deadline = idf_clock_us() / 1000 + 400;
        } else if (result == TOUCH_LOCK || result == TOUCH_PROGRESS) {
            if (result == TOUCH_LOCK) {
                memcpy(s->bssid, f + (s->touch.direction == 1 ? 4 : 10), 6);
                s->primary = 0;
            }
            s->phase = LOCKED;
            s->deadline = idf_clock_us() / 1000 + LOCK_MS;
        } else if (result == TOUCH_COMPLETE) {
            s->complete = true;
            return;
        }
    }
}

static bool retune_pending(const session_t *s)
{
    return s->phase == LOCKED && !s->complete && s->primary && s->primary != idf.current;
}

unsigned sc_wait(int64_t now)
{
    if (retune_pending(session)) {
        return 0;
    }
    int64_t left = session->deadline - now;
    return left > 0 ? (unsigned)left : 0;
}

static void next_channel(session_t *s, int64_t now)
{
    if (s->phase == SURVEY && !s->remaining) {
        if (!sc_post(SC_EVENT_SCAN_DONE, NULL, 0, s->log)) {
            s->deadline = now + 20;
            return;
        }
        s->phase = SEARCH;
        s->expires = now + (45 + atomic_load(&timeout_s)) * 1000;
    }
    if (!s->remaining) {
        // Alternate busy channels with a full sweep. A lost beacon must
        // never exclude a permitted channel from provisioning.
        s->preferred = s->seen && !s->preferred;
        s->remaining = s->preferred ? s->seen : s->allowed;
    }
    unsigned channel = __builtin_ctz(s->remaining);
    s->remaining &= ~(1u << channel);
    if (tune(channel) != ESP_OK) {
        sc_stop();
        return;
    }
    s->extended = false;
    s->deadline = now + (s->phase == SURVEY ? SWEEP_MS : s->fast ? 100 : 200);
}

#ifdef CONFIG_CEDARMAC_AIRKISS
// AirKiss carries no phone IP in its setup data. After joining, the phone
// may still be sending setup datagrams to our station. Use only their
// headers and only for the phone and BSSID that completed this session.
void sc_airkiss_reply_to(const uint8_t *eth, size_t size, const uint8_t ap[6])
{
    session_t *s = session;
    if (!sc_airkiss_pending() ||
        size < 14 + 20 + 8 + 1 || memcmp(ap, s->bssid, 6) ||
        memcmp(eth + 6, s->air_phone, 6) || memcmp(eth + 12, "\x08\x00", 2)) {
        return;
    }
    const uint8_t *ip = eth + 14;
    unsigned len = (ip[2] << 8) | ip[3];
    if (ip[0] != 0x45 || ip[9] != 17 || (ip[6] & 0xbf) || ip[7] ||
        len < 29 || len > 28 + 511 || len > size - 14 ||
        memcmp(ip + 16, "\xff\xff\xff\xff", 4)) {
        return;
    }
    const uint8_t *udp = ip + 20;
    unsigned src = (udp[0] << 8) | udp[1], dst = (udp[2] << 8) | udp[3];
    unsigned datagram = (udp[4] << 8) | udp[5];
    if (src != 10000 || dst != 10001 || datagram != len - 20) {
        return;
    }
    unsigned sum = 0;
    for (unsigned i = 0; i < 20; i += 2) {
        sum += (ip[i] << 8) | ip[i + 1];
    }
    sum = (sum >> 16) + (sum & 0xffff);
    if (sum == 0xffff) {
        memcpy(s->ack.phone, ip + 12, 4);
    }
}
#endif

static void acknowledge(session_t *s, int64_t now, const uint8_t *ap)
{
    if (s->sent == ACK_COUNT) {
        if (sc_post(SC_EVENT_SEND_ACK_DONE, NULL, 0, s->log)) {
#ifdef CONFIG_CEDARMAC_AIRKISS
            if (s->ack.type == SC_TYPE_AIRKISS) {
                idf_radio_airkiss_listen(false);
            }
#endif
            s->phase = FINISHED;
        }
    } else if (ap && !memcmp(ap, s->bssid, 6) && now >= s->deadline) {
        memcpy(s->ack.mac, idf.mac[WIFI_IF_STA], 6);
        bool sent = sc_ack_poll(&s->ack);
        s->sent += sent;
        s->deadline = now + (sent ? 100 : 20);
    }
}

void sc_tick(int64_t now, const uint8_t *connected_ap)
{
    session_t *s = session;
    if (!s || s->phase >= ACK_STOPPED) {
        return;
    }
    if (s->phase == ACK) {
        acknowledge(s, now, connected_ap);
        return;
    }
    // Retune outside the DMA loop. Keep the locked sender, decoded blocks
    // and original deadline. APSTA's allowed mask contains only its home.
    if (retune_pending(s) && tune(s->primary) != ESP_OK) {
        sc_stop();
        return;
    }
    if (s->phase == LOCKED && !s->found) {
        if (!sc_post(SC_EVENT_FOUND_CHANNEL, NULL, 0, s->log)) {
            if (s->deadline <= now) {
                s->deadline = now + 20;
            }
            return;
        }
        s->found = true;
    }
    if (s->complete) {
        s->phase = DELIVER;
        smartconfig_event_got_ssid_pswd_t *e = &s->touch.event;
        if (tune(idf.home) != ESP_OK || !sc_post(SC_EVENT_GOT_SSID_PSWD, e, sizeof(*e), s->log)) {
            s->deadline = now + 20;
            return;
        }
        release_radio();
        memcpy(s->bssid, e->bssid, 6);
        s->ack.token = e->token;
        s->ack.type = e->type;
        if (e->type == SC_TYPE_ESPTOUCH_V2) {
            memcpy(s->reserved, s->touch.v2.reserved, sizeof(s->reserved));
        }
#ifdef CONFIG_CEDARMAC_AIRKISS
        if (e->type == SC_TYPE_AIRKISS) {
            const touch_guide_t *guide = &s->touch.air_guides[s->touch.direction - 1];
            memcpy(s->air_phone, guide->phone, sizeof(s->air_phone));
        }
#endif
        memcpy(s->ack.phone, e->cellphone_ip, 4);
        wipe(s->key, sizeof(s->key));
        wipe(&s->touch, sizeof(s->touch));
        s->phase = ACK;
        s->deadline = now;
        return;
    }
    bool restart = s->phase != SURVEY && now >= s->expires;
    if (restart || now >= s->deadline) {
        wipe(&s->touch, sizeof(s->touch));
        s->touch.type = protocol;
        s->touch.key = s->encrypted ? s->key : NULL;
        s->found = false;
        if (restart) {
            s->phase = SURVEY;
            s->remaining = s->allowed;
            s->seen = 0;
            s->preferred = false;
        } else if (s->phase == LOCKED) {
            s->phase = SEARCH;
        }
        next_channel(s, now);
    }
}
