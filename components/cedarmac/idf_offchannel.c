// SPDX-License-Identifier: MIT
// Serialize one temporary channel visit. With an associated station the
// AP must acknowledge buffering before the radio can leave its channel.
#include "idf_driver.h"
#include "dot11.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum { CONNECTED_LIMIT_MS = 500, PREPARE_MS = 250, ACTION_MAX = HEADER + 2304,
       PM_TRIES = 3, PM_RETRY_US = 20000 };
typedef enum {
    IDLE, PREPARE, BUFFER, RETRY_BUFFER, DEPART, LISTEN, RETURN, WAKE, RETRY_WAKE, FINISH,
} phase_t;
typedef enum { ROC, ACTION, NOW_ROC, NOW_TX } kind_t;

typedef struct {
    kind_t kind;
    phase_t phase;
    wifi_interface_t role;
    wifi_second_chan_t second;
    uint8_t channel, id, bssid[6], restore_attempts, pm_attempts;
    uint32_t duration;
    int64_t deadline;
    wifi_action_rx_cb_t rx;
    wifi_action_roc_done_cb_t done;
    bool broadcast, no_ack, move, buffered, monitor;
    bool cancelled, failed, sent;
    size_t length;
    uint8_t *frame;
} visit_t;

static visit_t visit;
static uint8_t next_id;

static bool peer_visit(kind_t kind)
{
    return kind == NOW_ROC || kind == NOW_TX;
}

bool idf_visit_busy(void)
{
    return visit.phase != IDLE;
}

bool idf_visit_paused(void)
{
    return visit.move && visit.phase >= BUFFER;
}

bool idf_visit_leaving(void)
{
    return visit.phase == PREPARE && visit.move;
}

static bool listening(void)
{
    return visit.phase == LISTEN && !visit.cancelled && idf_clock_us() < visit.deadline;
}

bool idf_visit_raw(wifi_interface_t role)
{
    return visit.kind == ROC && visit.role == role && listening();
}

wifi_second_chan_t idf_visit_secondary(void)
{
    return visit.second;
}

bool idf_visit_null(void)
{
    return visit.phase == BUFFER || visit.phase == WAKE;
}

static esp_err_t cancel(kind_t kind, wifi_interface_t role, uint8_t id)
{
    if (!idf_visit_busy() || !id || visit.id != id || role != visit.role ||
        visit.kind != kind || visit.cancelled || visit.phase >= RETURN) {
        return ESP_ERR_INVALID_ARG;
    }
    visit.cancelled = true;
    return ESP_OK;
}

static esp_err_t validate(const visit_t *v)
{
    if (v->role == WIFI_IF_STA ? !idf_station() : v->role != WIFI_IF_AP || !idf_ap()) {
        return ESP_ERR_WIFI_MODE;
    }
    if (!v->duration || !sta_in_channels(idf.channels, v->channel) ||
        (v->broadcast && idf.mode == WIFI_MODE_APSTA)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (v->second != WIFI_SECOND_CHAN_NONE) {
        if ((v->second != WIFI_SECOND_CHAN_ABOVE && v->second != WIFI_SECOND_CHAN_BELOW) ||
            !sta_in_channels(idf.channels, v->channel + (v->second == WIFI_SECOND_CHAN_ABOVE ? 4 : -4))) {
            return ESP_ERR_INVALID_ARG;
        }
        if (idf_bandwidth(v->role) != WIFI_BW40 || !idf_country_ht40(&idf.country) ||
            v->channel == idf.home) {
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    if (idf.connecting) {
        return ESP_FAIL;
    }
    if (idf_visit_busy()) {
        return ESP_ERR_WIFI_ROC_IN_PROGRESS;
    }
    if (idf.current != idf.home || idf.scanning || idf.ap_target || idf.roaming ||
        idf.transmitting || (!peer_visit(v->kind) && idf_now_busy())) {
        return ESP_ERR_WIFI_STATE;
    }
    // A single radio cannot serve SoftAP clients while tuned elsewhere.
    if (v->channel != idf.home &&
        (idf_ap() || (idf.connected && v->duration > CONNECTED_LIMIT_MS))) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

static esp_err_t begin(visit_t *v, uint8_t *op_id, const uint8_t *bssid,
                       const wifi_action_tx_req_t *tx, const now_channel_request_t *peer)
{
    esp_err_t err = validate(v);
    if (err != ESP_OK) {
        return err;
    }
    if (v->role == WIFI_IF_AP) {
        bssid = idf.mac[WIFI_IF_AP];
    }
    if (bssid) {
        memcpy(v->bssid, bssid, 6);
    }
    if (tx || v->rx) {
        // Also isolates the mutable RX callback from the DMA buffer that
        // other consumers still need. TX copies its bytes before RX starts.
        v->frame = malloc(v->rx ? ACTION_MAX : HEADER + tx->data_len);
        if (!v->frame) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (tx) {
        v->length = HEADER + tx->data_len;
        memset(v->frame, 0, HEADER);
        v->frame[0] = FC_ACTION;
        memcpy(v->frame + RA, tx->dest_mac, 6);
        memcpy(v->frame + TA, idf.mac[v->role], 6);
        if (same(tx->bssid, (uint8_t[6]){0})) {
            memset(v->frame + ADDR3, 255, 6);
        } else {
            memcpy(v->frame + ADDR3, tx->bssid, 6);
        }
        memcpy(v->frame + HEADER, tx->data, tx->data_len);
    }
    if (!++next_id) {
        ++next_id;
    }
    if (peer) {
        err = now_reserve(peer, next_id, &v->role);
        if (err != ESP_OK) {
            free(v->frame);
            return err;
        }
    }
    *op_id = v->id = next_id;
    v->move = v->channel != idf.home;
    v->phase = PREPARE;
    v->deadline = idf_clock_us() + PREPARE_MS * 1000;
    visit = *v;
    return ESP_OK;
}

esp_err_t idf_visit_roc(wifi_roc_req_t *r, const uint8_t *bssid)
{
    if (!r) {
        return ESP_ERR_INVALID_ARG;
    }
    if (r->type == WIFI_ROC_CANCEL) {
        return cancel(ROC, r->ifx, r->op_id);
    }
    if (r->type != WIFI_ROC_REQ) {
        return ESP_ERR_INVALID_ARG;
    }
    visit_t v = {
        .kind = ROC, .role = r->ifx, .channel = r->channel, .second = r->sec_channel,
        .duration = r->wait_time_ms, .rx = r->rx_cb, .done = r->done_cb,
        .broadcast = r->allow_broadcast,
    };
    return begin(&v, &r->op_id, bssid, NULL, NULL);
}

esp_err_t idf_visit_action(wifi_action_tx_req_t *r, const uint8_t *bssid)
{
    if (!r) {
        return ESP_ERR_INVALID_ARG;
    }
    if (r->type == WIFI_OFFCHAN_TX_CANCEL) {
        return cancel(ACTION, r->ifx, r->op_id);
    }
    if (r->type != WIFI_OFFCHAN_TX_REQ || !r->data_len || r->data_len > IDF_RAW_MAX - HEADER ||
        same(r->dest_mac, (uint8_t[6]){0})) {
        return ESP_ERR_INVALID_ARG;
    }
    visit_t v = {
        .kind = ACTION, .role = r->ifx, .channel = r->channel, .second = r->sec_channel,
        .duration = r->wait_time_ms, .rx = r->rx_cb, .no_ack = r->no_ack,
    };
    return begin(&v, &r->op_id, bssid, r, NULL);
}

esp_err_t idf_visit_now(const now_channel_request_t *r)
{
    if (!r || !r->id) {
        return ESP_ERR_INVALID_ARG;
    }
    kind_t kind = r->tx ? NOW_TX : NOW_ROC;
    if (r->cancel) {
        esp_err_t err = cancel(kind, visit.role, *r->id);
        // Close the peer queue before the caller can submit another send.
        return err == ESP_OK ? now_reserve(r, 0, NULL) : err;
    }
    visit_t v = {
        .kind = kind, .role = idf_station() ? WIFI_IF_STA : WIFI_IF_AP,
        .channel = r->channel, .second = r->second, .duration = r->duration,
    };
    return begin(&v, r->id, NULL, NULL, r);
}

void idf_visit_rx(const uint8_t *p, size_t n, uint8_t channel)
{
    if (!visit.rx || channel != visit.channel || !listening() ||
        n <= HEADER || n > ACTION_MAX || p[0] != FC_ACTION || (p[1] & ~0x38) ||
        (p[SEQUENCE] & 15) || !idf_unicast(p + TA) || same(p + TA, idf.mac[visit.role])) {
        return;
    }
    if (p[RA] & 1) {
        if (!visit.broadcast && !is_broadcast(p + ADDR3) &&
            (!idf_unicast(visit.bssid) || !same(p + ADDR3, visit.bssid))) {
            return;
        }
    } else if (!same(p + RA, idf.mac[visit.role])) {
        return;
    }
    memcpy(visit.frame, p, n);
    visit.rx(visit.frame, visit.frame + HEADER, n - HEADER, channel);
}

static void tx_status(wifi_action_tx_status_type_t status)
{
    wifi_event_action_tx_status_t event = {
        .ifx = visit.role, .context = (uint32_t)(uintptr_t)visit.rx,
        .status = status, .op_id = visit.id, .channel = visit.channel,
    };
    idf_event(WIFI_EVENT_ACTION_TX_STATUS, &event, sizeof(event));
}

void idf_visit_tx_done(bool success)
{
    if (visit.kind == ACTION && !visit.cancelled && !visit.failed) {
        if (success) {
            visit.sent = true;
            tx_status(WIFI_ACTION_TX_DONE);
        } else {
            visit.failed = true;
        }
    }
}

void idf_visit_ack(bool success)
{
    if (!idf_visit_null()) {
        return;
    }
    bool buffer = visit.phase == BUFFER;
    if (!success && visit.pm_attempts < PM_TRIES) {
        // A whole burst of immediate MAC retries can miss its ACK just
        // after a retune or PHY wake. Reassert the same PM state later.
        visit.phase = buffer ? RETRY_BUFFER : RETRY_WAKE;
        visit.deadline = idf_clock_us() + PM_RETRY_US * visit.pm_attempts;
    } else {
        visit.failed |= !success;
        visit.phase = buffer ? DEPART : FINISH;
    }
}

static void finish(void)
{
    if (visit.monitor) {
        idf_radio_listen(false);
    }
    free(visit.frame);
    if (peer_visit(visit.kind)) {
        now_visit_end(idf.current == idf.home);
    }
    if (visit.kind == NOW_TX) {
        // Transmission status goes exclusively to the ESP-NOW callback.
        tx_status(visit.cancelled || visit.failed ? WIFI_ACTION_TX_OP_CANCELLED :
                  WIFI_ACTION_TX_DURATION_COMPLETED);
    } else if (visit.kind == ACTION) {
        tx_status(visit.cancelled ? WIFI_ACTION_TX_OP_CANCELLED :
                  visit.failed || !visit.sent ? WIFI_ACTION_TX_FAILED :
                  WIFI_ACTION_TX_DURATION_COMPLETED);
    } else {
        wifi_event_roc_done_t event = {
            .context = (uint32_t)(uintptr_t)visit.rx, .op_id = visit.id, .channel = visit.channel,
            .status = visit.cancelled || visit.failed ? WIFI_ROC_FAIL : WIFI_ROC_DONE,
        };
        if (visit.done) {
            visit.done(event.context, event.op_id, event.status);
        } else {
            idf_event(WIFI_EVENT_ROC_DONE, &event, sizeof(event));
        }
    }
    visit = (visit_t){0};
}

static bool restore(void)
{
    if (idf.current != idf.home) {
        if (idf_radio_visit(idf.home, WIFI_SECOND_CHAN_NONE, true) != ESP_OK) {
            return false;
        }
        idf.current = idf.home;
    }
    return true;
}

void idf_visit_abort(void)
{
    if (idf_visit_busy()) {
        visit.cancelled = true;
        bool peer = peer_visit(visit.kind);
        if (idf.transmitting || (peer && !now_visit_drain())) {
            idf_radio_drain_aux();
        }
        if (!idf.transmitting && (!peer || now_visit_drain())) {
            restore();
        }
        finish();
    }
}

unsigned idf_visit_wait(void)
{
    if (!idf_visit_busy()) {
        return UINT_MAX;
    }
    if (visit.phase != LISTEN || visit.cancelled || visit.failed) {
        return 1;
    }
    int64_t left = visit.deadline - idf_clock_us();
    return left > 0 ? (left + 999) / 1000 : idf.transmitting ? 1 : 0;
}

static void depart(void)
{
    if (visit.move && idf_radio_visit(visit.channel, visit.second, false) != ESP_OK) {
        visit.failed = true;
        visit.phase = RETURN;
        return;
    }
    idf.current = visit.channel;
    if (visit.broadcast && visit.rx) {
        idf_radio_listen(true);
        visit.monitor = true;
    }
    visit.phase = LISTEN;
    visit.deadline = idf_clock_us() + (int64_t)visit.duration * 1000;
    if (peer_visit(visit.kind)) {
        now_visit_start();
    }
    if (visit.kind == ACTION &&
        idf_tx_action(visit.role, visit.frame, visit.length, visit.no_ack) != ESP_OK) {
        visit.failed = true;
    }
}

void idf_visit_tick(bool ready, bool conflict)
{
    if (!idf_visit_busy()) {
        return;
    }
    visit.cancelled |= conflict;
    // Never retune with a null frame or an action still owned by DMA.
    if (idf_visit_null()) {
        return;
    }
    if (visit.phase == RETRY_WAKE || (visit.phase == RETRY_BUFFER && !visit.cancelled)) {
        if (idf_clock_us() < visit.deadline) {
            return;
        }
        bool buffer = visit.phase == RETRY_BUFFER;
        if (idf_radio_pm(buffer)) {
            ++visit.pm_attempts;
            visit.phase = buffer ? BUFFER : WAKE;
            return;
        }
        visit.failed = true;
        visit.phase = buffer ? RETURN : FINISH;
    }
    if (visit.phase == PREPARE && !visit.cancelled) {
        if (idf_clock_us() >= visit.deadline) {
            visit.failed = true;
        } else if (!ready) {
            return;
        } else if (visit.move && idf.connected) {
            if (idf_radio_pm(true)) {
                visit.buffered = true;
                visit.pm_attempts = 1;
                visit.phase = BUFFER;
                return;
            }
            visit.failed = true;
        } else {
            visit.phase = DEPART;
        }
    }
    if (visit.phase == DEPART && !visit.cancelled && !visit.failed) {
        depart();
    }
    if ((listening() && !visit.failed) || idf.transmitting) {
        return;
    }
    if (peer_visit(visit.kind) && !now_visit_drain()) {
        return;
    }
    if (visit.phase != FINISH) {
        visit.phase = RETURN;
        if (!restore()) {
            if (++visit.restore_attempts < 3) {
                return;
            }
            // Never send a wake frame on the wrong channel.
            visit.failed = true;
            finish();
            if (idf.connected) {
                idf_disconnected(WIFI_REASON_CONNECTION_FAIL);
            }
            return;
        }
        if (visit.buffered && idf.connected) {
            if (idf_radio_pm(false)) {
                visit.pm_attempts = 1;
                visit.phase = WAKE;
                return;
            }
            visit.failed = true;
        }
    }
    finish();
}
