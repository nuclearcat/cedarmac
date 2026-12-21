// SPDX-License-Identifier: MIT
#include "classic_link.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_l2cap_bt_api.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// Exercise the built-in Bluedroid VFS directly. The test advertises no
// service, handles no application data and needs no device discovery.
enum { PSM = 0x1001, PAYLOAD = 32 };
static esp_bd_addr_t peer;
static bool client, started;
static atomic_bool ready, connected;
static atomic_uint completed, failures;

static void traffic(void *arg)
{
    int fd = (intptr_t)arg;
    uint8_t sent[PAYLOAD] = "CedarMAC Classic", received[PAYLOAD];
    for (uint32_t seq = 1; connected && !failures; ++seq) {
        memcpy(sent + PAYLOAD - sizeof(seq), &seq, sizeof(seq));
        if (client && write(fd, sent, PAYLOAD) != PAYLOAD) {
            ++failures;
            break;
        }
        size_t n = 0;
        for (unsigned wait = 0; wait < 200 && connected; ++wait) {
            ssize_t count = read(fd, received + n, PAYLOAD - n);
            if (count < 0) {
                break;
            }
            n += count;
            if (n == PAYLOAD) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (n != PAYLOAD || memcmp(sent, received, PAYLOAD) ||
            (!client && write(fd, received, PAYLOAD) != PAYLOAD)) {
            ++failures;
            break;
        }
        ++completed;
        if (client) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    vTaskDelete(NULL);
}

static void on_l2cap(esp_bt_l2cap_cb_event_t event, esp_bt_l2cap_cb_param_t *p)
{
    switch (event) {
    case ESP_BT_L2CAP_INIT_EVT:
        if (p->init.status || esp_bt_l2cap_vfs_register() != ESP_OK) {
            ++failures;
        }
        break;
    case ESP_BT_L2CAP_VFS_REGISTER_EVT:
        if (p->vfs_register.status ||
            (client ? esp_bt_l2cap_connect(ESP_BT_L2CAP_SEC_NONE, PSM, peer) :
                      esp_bt_l2cap_start_srv(ESP_BT_L2CAP_SEC_NONE, PSM)) != ESP_OK) {
            ++failures;
        }
        break;
    case ESP_BT_L2CAP_START_EVT:
        if (p->start.status ||
            esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE) != ESP_OK) {
            ++failures;
        } else {
            ready = true;
        }
        break;
    case ESP_BT_L2CAP_CL_INIT_EVT:
        if (p->cl_init.status) {
            ++failures;
        }
        break;
    case ESP_BT_L2CAP_OPEN_EVT:
        if (p->open.status || connected || p->open.fd < 0 || p->open.tx_mtu < PAYLOAD ||
            memcmp(p->open.rem_bda, peer, sizeof(peer))) {
            ++failures;
            if (!p->open.status && p->open.fd >= 0) {
                close(p->open.fd);
            }
            break;
        }
        connected = true;
        if (esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE) != ESP_OK ||
            xTaskCreatePinnedToCore(traffic, "classic-echo", 3072, (void *)(intptr_t)p->open.fd,
                                    4, NULL, 1) != pdPASS) {
            ++failures;
        }
        break;
    case ESP_BT_L2CAP_CLOSE_EVT:
        connected = false;
        ++failures;
        break;
    default:
        break;
    }
}

static bool address_bytes(uint8_t *dest, const char *hex, size_t n)
{
    const char *digits = "0123456789abcdef";
    for (size_t i = 0; i < n; ++i) {
        const char *hi = strchr(digits, hex[2 * i]);
        const char *lo = strchr(digits, hex[2 * i + 1]);
        if (!hi || !lo) {
            return false;
        }
        dest[i] = (hi - digits) * 16 + (lo - digits);
    }
    return true;
}

static esp_err_t start(const char *cmd)
{
    if (started) {
        return ESP_ERR_INVALID_STATE;
    }
    client = *cmd == 'C';
    esp_bd_addr_t local = {client ? 2 : 6};
    size_t len = strlen(cmd);
    // Two boards derive complementary addresses from the same suffix.
    // A Linux client keeps its own address, supplied to the server only.
    if ((len != 11 && (client || len != 23)) || !address_bytes(local + 1, cmd + 1, 5)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len == 11) {
        memcpy(peer, local, sizeof(peer));
        peer[0] ^= 4;
    } else if (!address_bytes(peer, cmd + 11, sizeof(peer))) {
        return ESP_ERR_INVALID_ARG;
    }
    started = true;
    esp_bt_controller_config_t controller = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_bluedroid_config_t host = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_iface_mac_addr_set(local, ESP_MAC_BT);
#ifdef CONFIG_BTDM_CTRL_MODE_BR_EDR_ONLY
    // Return the unused BLE region before starting the controller. This
    // fixture only uses Classic until reset, including Wi-Fi restarts.
    if (err == ESP_OK) {
        err = esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
    }
#endif
    if (err == ESP_OK) {
        err = esp_bt_controller_init(&controller);
    }
    if (err == ESP_OK) {
        err = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
    }
    if (err == ESP_OK) {
        err = esp_bluedroid_init_with_cfg(&host);
    }
    if (err == ESP_OK) {
        err = esp_bluedroid_enable();
    }
    if (err != ESP_OK) {
        return err;
    }
    const uint8_t *addr = esp_bt_dev_get_address();
    if (!addr || memcmp(addr, local, sizeof(local))) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    err = esp_bt_l2cap_register_callback(on_l2cap);
    if (err == ESP_OK) {
        err = esp_bt_l2cap_init();
    }
    if (err != ESP_OK) {
        return err;
    }
    for (unsigned i = 0; i < 1200 && !failures; ++i) {
        if (client ? completed > 0 : ready) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return failures ? ESP_FAIL : ESP_ERR_TIMEOUT;
}

esp_err_t classic_link_command(const char *cmd)
{
    if (*cmd == 'C' || *cmd == 'P') {
        return start(cmd);
    }
    if (!strcmp(cmd, "R")) {
        printf("WIRE CLASSIC %u %u %u\n", (unsigned)connected, (unsigned)completed, (unsigned)failures);
        return ESP_OK;
    }
    return ESP_ERR_INVALID_ARG;
}
