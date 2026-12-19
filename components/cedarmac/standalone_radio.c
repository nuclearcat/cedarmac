// SPDX-License-Identifier: MIT
// Standalone worker. Only ESP-NOW enables an address and auto-ACK.
#include "cedarmac.h"
#include "esp32_radio.h"
#include "esp_timer.h"
#ifdef CONFIG_CEDARMAC_RX_INFO
#include "rx_services.h"
#endif
#ifdef CONFIG_CEDARMAC_NOW_ONLY
#include "now_radio.h"
#include "esp_event.h"
#include "esp_mac.h"
static uint8_t local[6];
static esp_timer_handle_t alarm_timer;
#endif
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static DMA_ATTR rx_queue_t rx;
static WORD_ALIGNED_ATTR uint8_t buffers[RX_POOL][RX_BUFFER_SIZE];
static TaskHandle_t worker;

static void wake(void)
{
    xTaskNotify(worker, 0, eNoAction);
}

static void drain(uint8_t channel)
{
    static uint8_t scratch[RX_DMA_MAX];
    for (unsigned used = 0; used < RX_POOL; ) {
        uint8_t *bytes;
        size_t len;
        unsigned count = rx_collect(rx.head, scratch, &bytes, &len);
        if (!count) {
            return;
        }
#ifdef CONFIG_CEDARMAC_RX_INFO
        rx_services_read(&bytes, &len, channel, 0);
#endif
        ESP_ERROR_CHECK(esp32_radio_recycle(&rx, count));
        used += count;
    }
    wake();
}

#ifdef CONFIG_CEDARMAC_NOW_ONLY
static void alarm_wake(void *arg)
{
    wake();
}

static void report_visit(const now_visit_t *v, bool completed)
{
    if (v->tx) {
        wifi_event_action_tx_status_t event = {
            .ifx = v->role, .channel = v->channel, .op_id = v->id,
            .status = completed ? WIFI_ACTION_TX_DURATION_COMPLETED : WIFI_ACTION_TX_OP_CANCELLED,
        };
        esp_event_post(WIFI_EVENT, WIFI_EVENT_ACTION_TX_STATUS, &event, sizeof(event), 0);
    } else {
        wifi_event_roc_done_t event = {
            .channel = v->channel, .op_id = v->id,
            .status = completed ? WIFI_ROC_DONE : WIFI_ROC_FAIL,
        };
        esp_event_post(WIFI_EVENT, WIFI_EVENT_ROC_DONE, &event, sizeof(event), 0);
    }
}

// This build has no station association or beacon schedule to suspend.
// The peer table holds the request until the worker returns home.
static unsigned service_visit(uint8_t *channel, uint8_t home)
{
    static int64_t deadline;
    static unsigned retries;
    now_visit_t v;
    if (!now_visit_pending(&v)) {
        if (*channel != home && esp32_radio_tune(home, 0) == ESP_OK) {
            *channel = home;
            now_home(home, true, false);
        }
        return 50;
    }
    if (!v.cancelled && !deadline &&
        (*channel == v.channel || esp32_radio_tune(v.channel, 0) == ESP_OK)) {
        *channel = v.channel;
        deadline = esp_timer_get_time() + (int64_t)v.duration * 1000;
        now_visit_start();
    }
    int64_t left = deadline - esp_timer_get_time();
    if (!v.cancelled && left > 0) {
        return left > 50000 ? 50 : (left + 999) / 1000;
    }
    if (!now_visit_drain()) {
        return 1;
    }
    if (*channel != home) {
        if (esp32_radio_tune(home, 0) == ESP_OK) {
            *channel = home;
        } else if (++retries < 3) {
            return 1;
        }
    }
    bool completed = deadline && *channel == home;
    deadline = retries = 0;
    bool cancelled = now_visit_end(*channel == home);
    report_visit(&v, completed && !cancelled);
    return 50;
}
#endif

static void radio(void *arg)
{
    const uint8_t home = (uintptr_t)arg;
    uint8_t channel = home;
    intr_handle_t interrupt;
    ESP_ERROR_CHECK(esp32_radio_init());
    ESP_ERROR_CHECK(esp32_radio_tune(channel, 0));
#ifdef CONFIG_CEDARMAC_NOW_ONLY
    wmac_filter(ESP32_WMAC, local, local);
#endif
    rx_queue_init(&rx, buffers);
    WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)rx.head;
    ESP_ERROR_CHECK(esp32_radio_enable_rx(&interrupt));
    int64_t noise = esp_timer_get_time() + 307200;
    for (;;) {
#ifdef CONFIG_CEDARMAC_RX_INFO
        rx_services_sync(ESP32_WMAC);
#endif
        drain(channel);
        unsigned wait = 50;
#ifdef CONFIG_CEDARMAC_NOW_ONLY
        wait = service_visit(&channel, home);
        now_radio_service(NULL, NULL);
#endif
        int64_t now = esp_timer_get_time();
        if (now >= noise) {
            esp32_radio_check_noise(NULL);
            noise = now + 307200;
        }
        uint32_t cause = 0;
        TickType_t ticks = pdMS_TO_TICKS(wait - 1) + 1;
#ifdef CONFIG_CEDARMAC_NOW_ONLY
        now_plan_t plan = now_radio_plan();
        radio_wait_t nap = {.timer = alarm_timer, .interrupt = interrupt, .head = rx.head};
        if (channel != home || rx_services_active() || !now_radio_doze(&nap, plan, &cause)) {
            radio_wait_on(alarm_timer, plan.edge, ticks, &cause);
        }
#else
        xTaskNotifyWait(0, UINT32_MAX, &cause, ticks);
#endif
        esp32_radio_handle_irq(cause);
    }
}

#ifdef CONFIG_CEDARMAC_NOW_ONLY
esp_err_t cedarmac_esp_now_start(unsigned channel)
#else
esp_err_t cedarmac_monitor_start(unsigned channel)
#endif
{
    if (worker) {
        return ESP_ERR_INVALID_STATE;
    }
#ifdef CONFIG_CEDARMAC_NOW_ONLY
    if (!channel || channel > 11) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = esp_read_mac(local, ESP_MAC_WIFI_STA);
    if (err != ESP_OK) {
        return err;
    }
    const esp_timer_create_args_t alarm = {.callback = alarm_wake, .name = "cedar-now"};
    err = esp_timer_create(&alarm, &alarm_timer);
    if (err != ESP_OK) {
        return err;
    }
#else
    if (!channel || channel > 13) {
        return ESP_ERR_INVALID_ARG;
    }
#endif
    if (xTaskCreatePinnedToCore(radio, "cedarmac-radio", 8192, (void *)(uintptr_t)channel,
                                22, &worker, 0) != pdPASS) {
#ifdef CONFIG_CEDARMAC_NOW_ONLY
        esp_timer_delete(alarm_timer);
        alarm_timer = NULL;
#endif
        return ESP_ERR_NO_MEM;
    }
#ifdef CONFIG_CEDARMAC_RX_INFO
    rx_services_init(wake);
#endif
#ifdef CONFIG_CEDARMAC_NOW_ONLY
    now_attach(local, NULL, wake);
    now_home(channel, true, false);
#endif
    return ESP_OK;
}
