// SPDX-License-Identifier: MIT
// Exercise the ESP-IDF BLE stack concurrently with the two Wi-Fi drivers.
// Use one directed connection, a fresh address pair and no persistent store.
#include "ble_link.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static const char label[] = "CedarMAC pair";
static ble_addr_t peer, local;
static bool central, started, pending;
static atomic_bool ready, connected;
static atomic_uint reads, failures;
static uint16_t link_handle, name_handle;
static struct ble_npl_callout next_read;

static int received(uint16_t conn, const struct ble_gatt_error *error,
                    struct ble_gatt_attr *attr, void *arg)
{
    char data[sizeof(label) - 1];
    pending = false;
    if (error->status || !attr || OS_MBUF_PKTLEN(attr->om) != sizeof(data) ||
        os_mbuf_copydata(attr->om, 0, sizeof(data), data) || memcmp(data, label, sizeof(data))) {
        ++failures;
    } else {
        ++reads;
    }
    return 0;
}

static void tick(struct ble_npl_event *event)
{
    if (!atomic_load(&connected)) {
        return;
    }
    if (!pending) {
        pending = true;
        if (ble_gattc_read(link_handle, name_handle, received, NULL)) {
            pending = false;
            ++failures;
        }
    }
    if (ble_npl_callout_reset(&next_read, ble_npl_time_ms_to_ticks32(100))) {
        ++failures;
    }
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
        struct ble_gap_conn_desc desc;
        if (event->connect.status || ble_gap_conn_find(event->connect.conn_handle, &desc) ||
            ble_addr_cmp(&peer, &desc.peer_ota_addr)) {
            ++failures;
            break;
        }
        link_handle = event->connect.conn_handle;
        connected = true;
        if (central) {
            tick(NULL);
        }
        break;
    }
    case BLE_GAP_EVENT_DISCONNECT:
        connected = false;
        ++failures;
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (!connected) {
            ++failures;
        }
        break;
    default:
        break;
    }
    return 0;
}

static void sync_host(void)
{
    // Both boards use the same built-in GAP service table. Read the
    // device name on the other board without a discovery procedure.
    if (ble_hs_id_set_rnd(local.val) ||
        ble_gatts_find_chr(BLE_UUID16_DECLARE(BLE_SVC_GAP_UUID16),
                           BLE_UUID16_DECLARE(BLE_SVC_GAP_CHR_UUID16_DEVICE_NAME),
                           NULL, &name_handle)) {
        ++failures;
        return;
    }
    ready = true;
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static esp_err_t start(const char *cmd)
{
    if (started || strlen(cmd) != 11) {
        return ESP_ERR_INVALID_STATE;
    }
    central = cmd[0] == 'C';
    local.type = BLE_ADDR_RANDOM;
    const char *digits = "0123456789abcdef";
    for (unsigned i = 0; i < 5; ++i) {
        const char *hi = strchr(digits, cmd[1 + 2 * i]);
        const char *lo = strchr(digits, cmd[2 + 2 * i]);
        if (!hi || !lo) {
            return ESP_ERR_INVALID_ARG;
        }
        local.val[i] = (hi - digits) * 16 + (lo - digits);
    }
    local.val[5] = central ? 0xc1 : 0xc2;
    peer = local;
    peer.val[5] ^= 3;
    started = true;
    esp_err_t result = nimble_port_init();
    if (result != ESP_OK) {
        return result;
    }
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_svc_gap_device_name_set(label)) {
        return ESP_FAIL;
    }
    ble_hs_cfg.sync_cb = sync_host;
    ble_npl_callout_init(&next_read, nimble_port_get_dflt_eventq(), tick, NULL);
    nimble_port_freertos_init(host_task);
    for (int i = 0; i < 300 && !ready && !failures; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!ready) {
        return ESP_ERR_TIMEOUT;
    }
    if (!central) {
        const struct ble_gap_adv_params params = {
            .conn_mode = BLE_GAP_CONN_MODE_DIR, .disc_mode = BLE_GAP_DISC_MODE_NON,
            .itvl_min = 48, .itvl_max = 80,
        };
        return ble_gap_adv_start(BLE_OWN_ADDR_RANDOM, &peer, 12000, &params, gap_event, NULL) ?
               ESP_FAIL : ESP_OK;
    }
    if (ble_gap_connect(BLE_OWN_ADDR_RANDOM, &peer, 9000, NULL, gap_event, NULL)) {
        return ESP_FAIL;
    }
    for (int i = 0; i < 1000 && !reads && !failures; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return connected && reads && !failures ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t ble_link_command(const char *cmd)
{
    if (*cmd == 'C' || *cmd == 'P') {
        return start(cmd);
    }
    if (!strcmp(cmd, "R")) {
        printf("WIRE BLE %u %u %u\n", (unsigned)connected, (unsigned)reads, (unsigned)failures);
        return ESP_OK;
    }
    return ESP_ERR_INVALID_ARG;
}
