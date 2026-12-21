// SPDX-License-Identifier: MIT
// Same application for stock ESP-IDF and CedarMAC. Use only with disposable emulator flash.
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_ap_get_sta_list.h"
#include "esp_wifi_netif.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "../../ap_client_fixture.h"

// IDF 6.1.1 declares this getter but its ESP32 archives lack the definition.
#pragma weak esp_wifi_get_csi_config

static const char *phase;
static SemaphoreHandle_t drained;
static ESP_EVENT_DEFINE_BASE(FENCE);
static EventGroupHandle_t events;
enum { SCANNED = BIT0, ONLINE = BIT1, OFFLINE = BIT2, LEASE = BIT3 };

static void observe(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == FENCE) {
        xSemaphoreGive(drained);
        return;
    }
    if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP) {
            puts("EVENT GOT_IP");
            xEventGroupSetBits(events, ONLINE);
        } else if (id == IP_EVENT_ASSIGNED_IP_TO_CLIENT) {
            ip_event_assigned_ip_to_client_t *lease = data;
            printf("EVENT AP_LEASE %d\n", lease->ip.addr == ESP_IP4TOADDR(192, 168, 4, 2));
            xEventGroupSetBits(events, LEASE);
        } else if (id == IP_EVENT_NETIF_UP) {
            puts("EVENT NETIF_UP");
        } else if (id == IP_EVENT_NETIF_DOWN) {
            puts("EVENT NETIF_DOWN");
        } else {
            printf("EVENT IP_%ld\n", (long)id);
        }
        return;
    }
    switch (id) {
    case WIFI_EVENT_HOME_CHANNEL_CHANGE: {
        wifi_event_home_channel_change_t *c = data;
        printf("EVENT HOME %u,%u,%u,%u\n", c->old_chan, c->old_snd, c->new_chan, c->new_snd);
        break;
    }
    case WIFI_EVENT_STA_START: puts("EVENT STA_START"); break;
    case WIFI_EVENT_STA_STOP: puts("EVENT STA_STOP"); break;
    case WIFI_EVENT_AP_START: puts("EVENT AP_START"); break;
    case WIFI_EVENT_AP_STOP: puts("EVENT AP_STOP"); break;
    case WIFI_EVENT_SCAN_DONE: {
        wifi_event_sta_scan_done_t *scan = data;
        printf("EVENT SCAN_DONE %u,%u\n", (unsigned)scan->status, scan->number);
        xEventGroupSetBits(events, SCANNED);
        break;
    }
    case WIFI_EVENT_STA_CONNECTED: {
        wifi_event_sta_connected_t *link = data;
        printf("EVENT STA_CONNECTED %u,%u,%u,%u\n", link->channel, link->authmode,
               link->aid, link->ssid_len);
        break;
    }
    case WIFI_EVENT_STA_DISCONNECTED:
        printf("EVENT STA_DISCONNECTED %u\n", ((wifi_event_sta_disconnected_t *)data)->reason);
        xEventGroupSetBits(events, OFFLINE);
        break;
    default: printf("EVENT WIFI_%ld\n", (long)id); break;
    }
}

static void wait_for(EventBits_t bits)
{
    EventBits_t got = xEventGroupWaitBits(events, bits, pdTRUE, pdFALSE, pdMS_TO_TICKS(6000));
    if (!(got & bits)) {
        printf("TIMEOUT %s\n", phase);
        ESP_ERROR_CHECK(ESP_ERR_TIMEOUT);
    }
}

static void stage(const char *next)
{
    // A Wi-Fi handler can enqueue a netif event behind the first fence.
    // Scans and DHCP also need explicit completion waits in the caller.
    for (int i = 0; i < 2; ++i) {
        ESP_ERROR_CHECK(esp_event_post(FENCE, 0, NULL, 0, pdMS_TO_TICKS(2000)));
        ESP_ERROR_CHECK(xSemaphoreTake(drained, pdMS_TO_TICKS(2000)) ? ESP_OK : ESP_ERR_TIMEOUT);
    }
    xEventGroupClearBits(events, SCANNED | ONLINE | OFFLINE | LEASE);
    phase = next;
    printf("STAGE %s\n", phase);
}

static void result(const char *key, const char *api, esp_err_t rc, const char *value)
{
    printf("CASE %s.%s %.*s %d %s %s\n", phase, key, (int)strcspn(api, "("), api,
           (int)rc, esp_err_to_name(rc), value);
}

#define TRY(key, fn) result(#key, #fn, (fn), "-")
#define READ(key, fn, fmt, ...) do { \
    esp_err_t rc_ = (fn); \
    char fields_[96] = "-"; \
    if (rc_ == ESP_OK) snprintf(fields_, sizeof(fields_), fmt, __VA_ARGS__); \
    result(#key, #fn, rc_, fields_); \
} while (0)

static void state(void)
{
    wifi_mode_t mode = WIFI_MODE_MAX;
    wifi_ps_type_t ps = WIFI_PS_NONE;
    uint32_t mask = 0;
    wifi_country_t country = {0};
    wifi_band_t band = 0;
    wifi_band_mode_t bands = 0;
    uint8_t ch = UINT8_MAX;
    wifi_second_chan_t second = WIFI_SECOND_CHAN_ABOVE;
    int8_t power = INT8_MIN;
    bool sniffer = true;
    READ(mode, esp_wifi_get_mode(&mode), "%d", mode);
    READ(ps, esp_wifi_get_ps(&ps), "%d", ps);
    READ(mask, esp_wifi_get_event_mask(&mask), "%lu", (unsigned long)mask);
    READ(country, esp_wifi_get_country(&country), "%d,%d,%d,%u,%u,%d,%d",
         country.cc[0], country.cc[1], country.cc[2], country.schan, country.nchan,
         country.policy, country.max_tx_power);
    READ(band, esp_wifi_get_band(&band), "%d", band);
    READ(band_mode, esp_wifi_get_band_mode(&bands), "%d", bands);
    READ(channel, esp_wifi_get_channel(&ch, &second), "%u,%d", ch, second);
    ch = UINT8_MAX;
    second = WIFI_SECOND_CHAN_ABOVE;
    READ(home, esp_wifi_get_home_channel(&ch, &second), "%u,%d", ch, second);
    READ(power, esp_wifi_get_max_tx_power(&power), "%d", power);
    READ(monitor, esp_wifi_get_promiscuous(&sniffer), "%d", sniffer);
}

static void link_state(void)
{
    int rssi = 0;
    // A disconnected getter can succeed without writing the output.
    uint16_t aid = UINT16_MAX, count = UINT16_MAX;
    wifi_phy_mode_t phy = 0;
    wifi_ap_record_t ap = {0};
    wifi_sta_list_t clients = {0};
    uint8_t peer[] = {2, 0, 0, 0, 0, 1};
    TRY(ap_info, esp_wifi_sta_get_ap_info(&ap));
    READ(aid, esp_wifi_sta_get_aid(&aid), "%u", aid);
    READ(phy, esp_wifi_sta_get_negotiated_phymode(&phy), "%d", phy);
    READ(rssi, esp_wifi_sta_get_rssi(&rssi), "%d", rssi);
    READ(clients, esp_wifi_ap_get_sta_list(&clients), "%d", clients.num);
    aid = UINT16_MAX;
    READ(peer, esp_wifi_ap_get_sta_aid(peer, &aid), "%u", aid);
    READ(count, esp_wifi_scan_get_ap_num(&count), "%u", count);
    TRY(stop_scan, esp_wifi_scan_stop());
    TRY(clear, esp_wifi_clear_ap_list());
    TRY(disconnect, esp_wifi_disconnect());
}

static void interface(wifi_interface_t role)
{
    uint8_t proto = 0, mac[6] = {0};
    uint16_t seconds = 0;
    wifi_bandwidth_t width = 0;
    wifi_bandwidths_t widths = {0};
    wifi_protocols_t protocols = {0};
    wifi_config_t cfg = {0};
    TRY(mac, esp_wifi_get_mac(role, mac));
    READ(protocol, esp_wifi_get_protocol(role, &proto), "%u", proto);
    READ(protocols, esp_wifi_get_protocols(role, &protocols), "%u", protocols.ghz_2g);
    READ(bw, esp_wifi_get_bandwidth(role, &width), "%u", width);
    READ(bws, esp_wifi_get_bandwidths(role, &widths), "%u", widths.ghz_2g);
    READ(inactive, esp_wifi_get_inactive_time(role, &seconds), "%u", seconds);
    TRY(config, esp_wifi_get_config(role, &cfg));
}

static void scan_params(void)
{
    wifi_scan_default_params_t d = {0};
    READ(defaults, esp_wifi_get_scan_parameters(&d), "%lu,%lu,%lu,%u,%u",
         d.scan_time.active.min, d.scan_time.active.max, d.scan_time.passive,
         d.home_chan_dwell_time, d.max_offchan_duration_ms);
    d = (wifi_scan_default_params_t)WIFI_SCAN_PARAMS_DEFAULT_CONFIG();
    d.home_chan_dwell_time = 29;
    TRY(short, esp_wifi_set_scan_parameters(&d));
    d.home_chan_dwell_time = 30;
    TRY(min, esp_wifi_set_scan_parameters(&d));
    d.home_chan_dwell_time = 150;
    TRY(max, esp_wifi_set_scan_parameters(&d));
    d.home_chan_dwell_time = 151;
    TRY(long, esp_wifi_set_scan_parameters(&d));
    d.home_chan_dwell_time = 80;
    d.scan_time.passive = 1501;
    TRY(passive, esp_wifi_set_scan_parameters(&d));
    d.scan_time.passive = 150;
    d.max_offchan_duration_ms = 200;
    TRY(offchannel, esp_wifi_set_scan_parameters(&d));
    TRY(reset, esp_wifi_set_scan_parameters(NULL));
    d = (wifi_scan_default_params_t){0};
    READ(reset_read, esp_wifi_get_scan_parameters(&d), "%lu,%lu,%lu,%u,%u",
         d.scan_time.active.min, d.scan_time.active.max, d.scan_time.passive,
         d.home_chan_dwell_time, d.max_offchan_duration_ms);
}

static void options(void)
{
    uint32_t mask = 0;
    char code[4] = {0};
    wifi_ps_type_t ps = WIFI_PS_NONE;
    TRY(masked, esp_wifi_set_event_mask(WIFI_EVENT_MASK_ALL));
    READ(mask, esp_wifi_get_event_mask(&mask), "%lu", (unsigned long)mask);
    TRY(unmask, esp_wifi_set_event_mask(WIFI_EVENT_MASK_NONE));
    TRY(save, esp_wifi_set_ps(WIFI_PS_MAX_MODEM));
    READ(ps, esp_wifi_get_ps(&ps), "%d", ps);
    TRY(awake, esp_wifi_set_ps(WIFI_PS_NONE));
    TRY(restore_ps, esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
    TRY(wake_interval, esp_wifi_connectionless_module_set_wake_interval(100));
    TRY(dynamic_cs, esp_wifi_set_dynamic_cs(false));
    TRY(band_2g, esp_wifi_set_band(WIFI_BAND_2G));
    TRY(mode_2g, esp_wifi_set_band_mode(WIFI_BAND_MODE_2G_ONLY));
    TRY(channel, esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE));
    TRY(power, esp_wifi_set_max_tx_power(40));
    TRY(quiet, esp_wifi_set_inactive_time(WIFI_IF_STA, 6));
    TRY(low_rssi, esp_wifi_set_rssi_threshold(-70));
    TRY(disable_11b, esp_wifi_config_11b_rate(WIFI_IF_STA, true));
    TRY(enable_11b, esp_wifi_config_11b_rate(WIFI_IF_STA, false));
    TRY(pmf, esp_wifi_disable_pmf_config(WIFI_IF_STA));
    TRY(country, esp_wifi_set_country_code("US", true));
    READ(code, esp_wifi_get_country_code(code), "%u,%u,%u", code[0], code[1], code[2]);
    TRY(country_reset, esp_wifi_set_country_code("01", true));
    TRY(fast_connect, esp_wifi_clear_fast_connect());
}

static void profile_checks(void)
{
    wifi_config_t sta = {.sta.ssid = "fixture"};
    wifi_config_t ap = {.ap = {.ssid = "example", .channel = 6, .max_connection = 3}};
    wifi_config_t read = {0};
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_APSTA));
    TRY(sta, esp_wifi_set_config(WIFI_IF_STA, &sta));
    READ(sta_read, esp_wifi_get_config(WIFI_IF_STA, &read), "%d,%d,%u,%d,%d,%d",
         !memcmp(read.sta.ssid, "fixture", 7), read.sta.channel, read.sta.listen_interval,
         read.sta.threshold.authmode, read.sta.pmf_cfg.capable, read.sta.pmf_cfg.required);
    sta.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    sta.sta.failure_retry_cnt = 2;
    TRY(retry, esp_wifi_set_config(WIFI_IF_STA, &sta));
    sta.sta.failure_retry_cnt = 0;
    sta.sta.sort_method = WIFI_CONNECT_AP_BY_SECURITY;
    TRY(sort, esp_wifi_set_config(WIFI_IF_STA, &sta));
    TRY(ap, esp_wifi_set_config(WIFI_IF_AP, &ap));
    READ(ap_read, esp_wifi_get_config(WIFI_IF_AP, &read), "%u,%u,%u,%u,%u,%u,%u",
         read.ap.ssid_len, read.ap.channel, read.ap.max_connection, read.ap.authmode,
         read.ap.beacon_interval, read.ap.dtim_period, (unsigned)read.ap.gtk_rekey_interval);
    ap.ap.beacon_interval = 200;
    TRY(beacon, esp_wifi_set_config(WIFI_IF_AP, &ap));
    ap.ap.beacon_interval = 100;
    ap.ap.dtim_period = 2;
    TRY(dtim, esp_wifi_set_config(WIFI_IF_AP, &ap));
    ap.ap.dtim_period = 1;
    ap.ap.gtk_rekey_interval = 7200;
    TRY(rekey, esp_wifi_set_config(WIFI_IF_AP, &ap));
}

static void settings(void)
{
    uint8_t mac[] = {2, 0, 0, 0, 0, 4}, read[6] = {0};
    TRY(mac, esp_wifi_set_mac(WIFI_IF_STA, mac));
    READ(read_mac, esp_wifi_get_mac(WIFI_IF_STA, read), "%d", !memcmp(mac, read, 6));
    uint8_t basic = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G, proto = 0;
    wifi_bandwidths_t widths = {.ghz_2g = WIFI_BW20};
    wifi_protocols_t protocols = {.ghz_2g = WIFI_PROTOCOL_11N};
    TRY(bw, esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW20));
    TRY(bws, esp_wifi_set_bandwidths(WIFI_IF_STA, &widths));
    TRY(proto, esp_wifi_set_protocol(WIFI_IF_STA, basic));
    READ(bg, esp_wifi_get_protocol(WIFI_IF_STA, &proto), "%u", proto);
    TRY(protos, esp_wifi_set_protocols(WIFI_IF_STA, &protocols));
    READ(bgn, esp_wifi_get_protocol(WIFI_IF_STA, &proto), "%u", proto);
    TRY(bad_role, esp_wifi_get_protocol(WIFI_IF_MAX, &proto));
    TRY(bad_mode, esp_wifi_set_mode(WIFI_MODE_MAX));
    wifi_country_t country = {.cc = "US", .schan = 1, .nchan = 11, .max_tx_power = 18,
                              .policy = WIFI_COUNTRY_POLICY_MANUAL};
    TRY(plan, esp_wifi_set_country(&country));
    TRY(reset, esp_wifi_set_country_code("01", true));
}

static void stopped(void)
{
    wifi_ap_record_t record = {0};
    uint16_t n = 1;
    READ(records, esp_wifi_scan_get_ap_records(&n, &record), "%u", n);
    TRY(record, esp_wifi_scan_get_ap_record(&record));
    TRY(wake, esp_wifi_force_wakeup_acquire());
    TRY(sleep, esp_wifi_force_wakeup_release());
    TRY(evict, esp_wifi_deauth_sta(0));
    TRY(clear_vendor, esp_wifi_set_vendor_ie(false, WIFI_VND_IE_TYPE_BEACON, WIFI_VND_IE_ID_0, NULL));
    TRY(clear_cb, esp_wifi_set_vendor_ie_cb(NULL, NULL));
    wifi_roc_req_t roc = {.ifx = WIFI_IF_STA, .type = WIFI_ROC_CANCEL};
    wifi_action_tx_req_t action = {.ifx = WIFI_IF_STA, .type = WIFI_OFFCHAN_TX_CANCEL};
    TRY(cancel_roc, esp_wifi_remain_on_channel(&roc));
    TRY(cancel_visit, esp_wifi_action_tx_req(&action));
    wifi_tx_rate_config_t rate = {.rate = WIFI_PHY_RATE_1M_L, .phymode = WIFI_PHY_MODE_11B};
    TRY(rate, esp_wifi_config_80211_tx_rate(WIFI_IF_STA, rate.rate));
    TRY(tx_config, esp_wifi_config_80211_tx(WIFI_IF_STA, &rate));
    TRY(clear_tx_cb, esp_wifi_register_80211_tx_cb(NULL));
    wifi_ftm_initiator_cfg_t ranging = {.channel = 6};
    wifi_ftm_report_entry_t report = {0};
    TRY(ftm_start, esp_wifi_ftm_initiate_session(&ranging));
    TRY(ftm_report, esp_wifi_ftm_get_report(&report, 1));
    TRY(ftm_offset, esp_wifi_ftm_resp_set_offset(0));
    TRY(ftm_end, esp_wifi_ftm_end_session());
    // A zero-length call cannot transmit a frame. TSF is a value, not an esp_err_t.
    const uint8_t empty[24] = {0};
    TRY(empty_tx, esp_wifi_80211_tx(WIFI_IF_STA, empty, 0, true));
    int64_t tsf = esp_wifi_get_tsf_time(WIFI_IF_STA);
    printf("VALUE %s.tsf esp_wifi_get_tsf_time %lld\n", phase, (long long)tsf);
    TRY(diag, esp_wifi_statis_dump(0));
}

static void capture_options(void)
{
    wifi_promiscuous_filter_t filter = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
    wifi_promiscuous_filter_t ctrl = {.filter_mask = WIFI_PROMIS_CTRL_FILTER_MASK_ALL};
    TRY(rx_cb, esp_wifi_set_promiscuous_rx_cb(NULL));
    READ(get, esp_wifi_get_promiscuous_filter(&filter), "%lu", (unsigned long)filter.filter_mask);
    READ(get_ctrl, esp_wifi_get_promiscuous_ctrl_filter(&ctrl), "%lu", (unsigned long)ctrl.filter_mask);
    TRY(off, esp_wifi_set_promiscuous(false));
    wifi_csi_config_t csi = {.lltf_en = true, .htltf_en = true};
    TRY(csi_cb, esp_wifi_set_csi_rx_cb(NULL, NULL));
    TRY(set_csi, esp_wifi_set_csi_config(&csi));
    memset(&csi, 0, sizeof(csi));
    if (esp_wifi_get_csi_config) {
        READ(get_csi, esp_wifi_get_csi_config(&csi), "%u,%u", csi.lltf_en, csi.htltf_en);
    } else {
        printf("SKIP %s.get_csi esp_wifi_get_csi_config\n", phase);
    }
    TRY(csi_off, esp_wifi_set_csi(false));
}

#ifdef CONFIG_CEDARMAC_IDF_API
void emu_station(bool enable);
#else
static void emu_station(bool enable) { (void)enable; }
#endif

static void scan_results(void)
{
    uint16_t count = UINT16_MAX;
    wifi_ap_record_t record = {0};
    READ(count, esp_wifi_scan_get_ap_num(&count), "%u", count);
    READ(first, esp_wifi_scan_get_ap_record(&record), "%u,%u", record.primary, record.authmode);
    TRY(clear, esp_wifi_clear_ap_list());
}

static void station(void)
{
    stage("running");
    state();
    interface(WIFI_IF_STA);
    link_state();
    TRY(deinit, esp_wifi_deinit());
    stage("scan_running");
    scan_params();
    stage("capture_running");
    capture_options();
    stage("tune");
    TRY(six, esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE));
    TRY(one, esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));

    stage("blocking");
    wifi_scan_config_t passive = {.scan_type = WIFI_SCAN_TYPE_PASSIVE,
                                  .scan_time.passive = 200, .channel = 1};
    TRY(scan, esp_wifi_scan_start(&passive, true));
    scan_results();
    stage("async");
    wifi_scan_config_t active = {.channel = 1};
    TRY(scan, esp_wifi_scan_start(&active, false));
    wait_for(SCANNED);
    scan_results();
    stage("cancel");
    passive.channel = 0;
    TRY(scan, esp_wifi_scan_start(&passive, false));
    TRY(cancel, esp_wifi_scan_stop());
    wait_for(SCANNED);
    TRY(clear, esp_wifi_clear_ap_list());

    stage("overlap");
    TRY(first, esp_wifi_scan_start(&passive, false));
    TRY(second, esp_wifi_scan_start(&passive, false));
    TRY(stop, esp_wifi_scan_stop());
    wait_for(SCANNED);
    TRY(clear, esp_wifi_clear_ap_list());

    stage("absent");
    wifi_config_t sta = {.sta = {.ssid = "absent", .channel = 1}};
    TRY(config, esp_wifi_set_config(WIFI_IF_STA, &sta));
    TRY(connect, esp_wifi_connect());
    wait_for(OFFLINE);
    stage("join");
    sta = (wifi_config_t){.sta = {.ssid = "fixture", .channel = 1,
                                 .scan_method = WIFI_FAST_SCAN, .failure_retry_cnt = 2}};
    TRY(config, esp_wifi_set_config(WIFI_IF_STA, &sta));
    TRY(connect, esp_wifi_connect());
    wait_for(ONLINE);
    stage("connected");
    wifi_ap_record_t record = {0};
    uint16_t aid = UINT16_MAX;
    int rssi = 0;
    wifi_phy_mode_t phy = 0;
    READ(assoc, esp_wifi_sta_get_ap_info(&record), "%u,%u", record.primary, record.authmode);
    READ(aid, esp_wifi_sta_get_aid(&aid), "%u", aid);
    READ(phy, esp_wifi_sta_get_negotiated_phymode(&phy), "%d", phy);
    TRY(rssi, esp_wifi_sta_get_rssi(&rssi));
    stage("leave");
    TRY(disconnect, esp_wifi_disconnect());
    wait_for(OFFLINE);
    stage("rejoin");
    TRY(connect, esp_wifi_connect());
    wait_for(ONLINE);
}

static void client_addresses(esp_netif_t *ap)
{
    wifi_sta_list_t clients = {0};
    wifi_sta_mac_ip_list_t ips;
    memset(&ips, 0xff, sizeof(ips));
    if (!ap) {
        TRY(no_clients, esp_wifi_ap_get_sta_list_with_ip(NULL, &ips));
        TRY(no_output, esp_wifi_ap_get_sta_list_with_ip(&clients, NULL));
        TRY(no_ap, esp_wifi_ap_get_sta_list_with_ip(&clients, &ips));
        return;
    }
    READ(clients, esp_wifi_ap_get_sta_list(&clients), "%d", clients.num);
    READ(addresses, esp_wifi_ap_get_sta_list_with_ip(&clients, &ips), "%d", ips.num);

    // The caller supplies the list. Preserve its order and clear stale IPs
    // even for a full list of addresses absent from both DHCP and ARP.
    clients.num = ESP_WIFI_MAX_CONN_NUM;
    for (int i = 0; i < clients.num; ++i) {
        clients.sta[i].mac[0] = 2;
        clients.sta[i].mac[5] = i + 1;
    }
    esp_err_t err = esp_wifi_ap_get_sta_list_with_ip(&clients, &ips);
    unsigned copied = 0, unknown = 0;
    for (int i = 0; i < clients.num; ++i) {
        copied += !memcmp(ips.sta[i].mac, clients.sta[i].mac, 6);
        unknown += ips.sta[i].ip.addr == 0;
    }
    char fields[48];
    snprintf(fields, sizeof(fields), "%d,%u,%u", ips.num, copied, unknown);
    result("unknown", "esp_wifi_ap_get_sta_list_with_ip", err, fields);

    // One conflicting ARP entry, one ARP-only address and one unknown.
    clients.num = 3;
    request_test_lease(ap, 4, clients.sta[0].mac);
    wait_for(LEASE);
    cache_test_address(ap, clients.sta[0].mac, ESP_IP4TOADDR(192, 168, 4, 222));
    cache_test_address(ap, clients.sta[1].mac, ESP_IP4TOADDR(192, 168, 4, 223));
    memset(&ips, 0xff, sizeof(ips));
    READ(resolved, esp_wifi_ap_get_sta_list_with_ip(&clients, &ips), "%d,%d,%d,%d",
         ips.num, ips.sta[0].ip.addr == ESP_IP4TOADDR(192, 168, 4, 2),
         ips.sta[1].ip.addr == ESP_IP4TOADDR(192, 168, 4, 223), ips.sta[2].ip.addr == 0);
}

static const uint8_t neighbor[6] = {2, 1, 2, 3, 4, 5};

static void radio(void)
{
    stage("addresses");
    client_addresses(NULL);
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    esp_netif_t *ap = esp_netif_create_default_wifi_ap();
    ESP_ERROR_CHECK(sta && ap ? ESP_OK : ESP_ERR_NO_MEM);
    TRY(no_rx, esp_wifi_netif_set_static_neighbor(WIFI_IF_AP, neighbor, true));
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = 0;
    stage("radio");
    TRY(init, esp_wifi_init(&cfg));
    TRY(ram, esp_wifi_set_storage(WIFI_STORAGE_RAM));
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(start, esp_wifi_start());
    TRY(awake, esp_wifi_set_ps(WIFI_PS_NONE));
    stage("restart");
    TRY(again, esp_wifi_start());
    emu_station(true);
    station();
    stage("stop");
    TRY(stop, esp_wifi_stop());
    emu_station(false);
    stage("restop");
    TRY(again, esp_wifi_stop());

    stage("softap");
    wifi_config_t profile = {.ap = {.ssid = "example", .channel = 6, .max_connection = 3}};
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_AP));
    TRY(config, esp_wifi_set_config(WIFI_IF_AP, &profile));
    TRY(start, esp_wifi_start());
    stage("softap_running");
    client_addresses(ap);
    TRY(nd_add, esp_wifi_netif_set_static_neighbor(WIFI_IF_AP, neighbor, true));
    TRY(nd_remove, esp_wifi_netif_set_static_neighbor(WIFI_IF_AP, neighbor, false));
    TRY(nd_missing, esp_wifi_netif_set_static_neighbor(WIFI_IF_AP, neighbor, false));
    TRY(again, esp_wifi_start());
    TRY(connect, esp_wifi_connect());
    TRY(scan, esp_wifi_scan_start(NULL, false));
    stage("softap_stop");
    TRY(stop, esp_wifi_stop());
    TRY(nd_add, esp_wifi_netif_set_static_neighbor(WIFI_IF_AP, neighbor, true));
    TRY(nd_remove, esp_wifi_netif_set_static_neighbor(WIFI_IF_AP, neighbor, false));
    stage("dual");
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_APSTA));
    TRY(start, esp_wifi_start());
    stage("dual_running");
    TRY(again, esp_wifi_start());
    stage("dual_stop");
    TRY(stop, esp_wifi_stop());

    stage("stop_scanning");
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(start, esp_wifi_start());
    wifi_scan_config_t scan = {.scan_type = WIFI_SCAN_TYPE_PASSIVE, .scan_time.passive = 200};
    TRY(scan, esp_wifi_scan_start(&scan, false));
    TRY(stop, esp_wifi_stop());
    stage("switch");
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(start, esp_wifi_start());
    wifi_mode_t mode = WIFI_MODE_MAX;
    stage("add_ap");
    TRY(dual, esp_wifi_set_mode(WIFI_MODE_APSTA));
    READ(mode, esp_wifi_get_mode(&mode), "%u", mode);
    stage("drop_sta");
    TRY(ap, esp_wifi_set_mode(WIFI_MODE_AP));
    READ(mode, esp_wifi_get_mode(&mode), "%u", mode);
    stage("revert");
    TRY(sta, esp_wifi_set_mode(WIFI_MODE_STA));
    READ(mode, esp_wifi_get_mode(&mode), "%u", mode);
    stage("switch_stop");
    TRY(stop, esp_wifi_stop());
    stage("null_mode");
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_NULL));
    TRY(start, esp_wifi_start());
    TRY(stop, esp_wifi_stop());
    stage("shutdown");
    TRY(deinit, esp_wifi_deinit());
    esp_netif_destroy_default_wifi(sta);
    esp_netif_destroy_default_wifi(ap);
}

// Reverse the order used in stopped() to check the full setter on its own.
// These calls only configure a rate. They send no test frames.
static void rates(void)
{
    wifi_tx_rate_config_t rate = {.rate = WIFI_PHY_RATE_1M_L, .phymode = WIFI_PHY_MODE_11B};
    TRY(tx_config, esp_wifi_config_80211_tx(WIFI_IF_STA, &rate));
    TRY(rate, esp_wifi_config_80211_tx_rate(WIFI_IF_STA, rate.rate));
}

static void start_and_read_home(void)
{
    uint8_t primary = UINT8_MAX;
    wifi_second_chan_t second = WIFI_SECOND_CHAN_ABOVE;
    TRY(start, esp_wifi_start());
    READ(home, esp_wifi_get_home_channel(&primary, &second), "%u,%d", primary, second);
}

// Keep these controls after the default-settings trace. Both drivers get
// the same persisted mode and width before we compare startup events.
static void explicit_settings(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    wifi_mode_t mode = WIFI_MODE_MAX;
    wifi_bandwidth_t width = 0;
    wifi_bandwidths_t widths = {.ghz_2g = WIFI_BW20};
    wifi_config_t profile = {.ap = {.ssid = "example", .channel = 6, .max_connection = 3}};
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    esp_netif_t *ap = esp_netif_create_default_wifi_ap();
    ESP_ERROR_CHECK(sta && ap ? ESP_OK : ESP_ERR_NO_MEM);
    stage("save20");
    TRY(init, esp_wifi_init(&cfg));
    TRY(storage, esp_wifi_set_storage(WIFI_STORAGE_FLASH));
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_APSTA));
    TRY(sta, esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW20));
    TRY(ap, esp_wifi_set_bandwidths(WIFI_IF_AP, &widths));
    TRY(close, esp_wifi_deinit());
    stage("reload20");
    TRY(init, esp_wifi_init(&cfg));
    READ(mode, esp_wifi_get_mode(&mode), "%d", mode);
    READ(sta, esp_wifi_get_bandwidth(WIFI_IF_STA, &width), "%u", width);
    width = 0;
    READ(ap, esp_wifi_get_bandwidth(WIFI_IF_AP, &width), "%u", width);
    TRY(ram, esp_wifi_set_storage(WIFI_STORAGE_RAM));

    stage("sta20");
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(inactive, esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW20));
    TRY(inactive_multi, esp_wifi_set_bandwidths(WIFI_IF_AP, &widths));
    TRY(invalid, esp_wifi_set_bandwidth(WIFI_IF_MAX, WIFI_BW20));
    rates();
    start_and_read_home();
    stage("rates_running");
    rates();
    TRY(stop, esp_wifi_stop());
    stage("rates_stopped");
    rates();

    stage("ap20");
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_AP));
    TRY(config, esp_wifi_set_config(WIFI_IF_AP, &profile));
    start_and_read_home();
    stage("ap20_stop");
    TRY(inactive, esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW20));
    TRY(inactive_multi, esp_wifi_set_bandwidths(WIFI_IF_STA, &widths));
    TRY(stop, esp_wifi_stop());
    stage("ap20_restart");
    start_and_read_home();
    stage("ap20_restop");
    TRY(stop, esp_wifi_stop());
    stage("dual20");
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_APSTA));
    start_and_read_home();
    stage("dual20_stop");
    TRY(stop, esp_wifi_stop());
    TRY(restore, esp_wifi_restore());
    READ(mode, esp_wifi_get_mode(&mode), "%d", mode);
    stage("restored_sta");
    TRY(mode, esp_wifi_set_mode(WIFI_MODE_STA));
    start_and_read_home();
    TRY(stop, esp_wifi_stop());
    TRY(close, esp_wifi_deinit());
    esp_netif_destroy_default_wifi(sta);
    esp_netif_destroy_default_wifi(ap);
}

static void interface_driver(wifi_interface_t role)
{
    stage(role == WIFI_IF_STA ? "driver_sta" : "driver_ap");
    wifi_netif_driver_t driver = esp_wifi_create_if_driver(role);
    printf("VALUE %s.create esp_wifi_create_if_driver %d\n", phase, driver != NULL);
    ESP_ERROR_CHECK(driver ? ESP_OK : ESP_ERR_NO_MEM);
    printf("VALUE %s.ready esp_wifi_is_if_ready_when_started %d\n", phase,
           esp_wifi_is_if_ready_when_started(driver));
    uint8_t mac[6], expected[6];
    TRY(cold, esp_wifi_get_if_mac(driver, mac));
    TRY(no_driver, esp_wifi_get_if_mac(NULL, mac));
    TRY(no_mac, esp_wifi_get_if_mac(driver, NULL));
    esp_netif_config_t config = ESP_NETIF_DEFAULT_WIFI_STA();
    if (role == WIFI_IF_AP) {
        config = (esp_netif_config_t)ESP_NETIF_DEFAULT_WIFI_AP();
    }
    esp_netif_t *iface = esp_netif_new(&config);
    ESP_ERROR_CHECK(iface ? ESP_OK : ESP_ERR_NO_MEM);
    TRY(unattached, esp_wifi_register_if_rxcb(driver, esp_netif_receive, iface));
    ESP_ERROR_CHECK(esp_netif_attach(iface, driver));
    ESP_ERROR_CHECK(esp_netif_get_io_driver(iface) == driver ? ESP_OK : ESP_FAIL);
    TRY(attached, esp_wifi_register_if_rxcb(driver, esp_netif_receive, iface));
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = 0;
    TRY(init, esp_wifi_init(&cfg));
    TRY(mode, esp_wifi_set_mode(role == WIFI_IF_STA ? WIFI_MODE_STA : WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_get_mac(role, expected));
    READ(mac, esp_wifi_get_if_mac(driver, mac), "%d", !memcmp(mac, expected, sizeof(mac)));
    TRY(no_callback, esp_wifi_register_if_rxcb(driver, NULL, iface));
    TRY(wrong_arg, esp_wifi_register_if_rxcb(driver, esp_netif_receive, driver));
    TRY(register, esp_wifi_register_if_rxcb(driver, esp_netif_receive, iface));
    TRY(replace, esp_wifi_register_if_rxcb(driver, esp_netif_receive, iface));
    TRY(nd_add, esp_wifi_netif_set_static_neighbor(role, neighbor, true));
    TRY(nd_remove, esp_wifi_netif_set_static_neighbor(role, neighbor, false));
    TRY(deinit, esp_wifi_deinit());
    esp_wifi_destroy_if_driver(driver);
    esp_netif_destroy(iface);
    TRY(destroyed, esp_wifi_netif_set_static_neighbor(role, neighbor, true));

    // Match the SDK's create_custom_wifi_interfaces test. The interface
    // retains its initial MAC before start and owns the driver handle.
    esp_netif_inherent_config_t base = *config.base;
    memcpy(base.mac, neighbor, sizeof(base.mac));
    iface = esp_netif_create_wifi(role, &base);
    ESP_ERROR_CHECK(iface ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_netif_get_mac(iface, mac));
    ESP_ERROR_CHECK(!memcmp(mac, neighbor, sizeof(mac)) ? ESP_OK : ESP_FAIL);
    esp_wifi_destroy_if_driver(esp_netif_get_io_driver(iface));
    esp_netif_destroy(iface);
}

static void interfaces(void)
{
    stage("neighbors");
    const uint8_t expected[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 1, 2, 0xff, 0xfe, 3, 4, 5};
    esp_ip6_addr_t address;
    memset(&address, 0xff, sizeof(address));
    esp_wifi_netif_get_ip6_linklocal_from_mac(&address, neighbor);
    printf("VALUE %s.linklocal esp_wifi_netif_get_ip6_linklocal_from_mac %d\n", phase,
           !memcmp(address.addr, expected, sizeof(expected)) && !address.zone);
    TRY(no_mac, esp_wifi_netif_set_static_neighbor(WIFI_IF_STA, NULL, true));
    TRY(no_role, esp_wifi_netif_set_static_neighbor(WIFI_IF_MAX, neighbor, true));
    TRY(unbound, esp_wifi_netif_set_static_neighbor(WIFI_IF_STA, neighbor, true));
    interface_driver(WIFI_IF_STA);
    interface_driver(WIFI_IF_AP);
}

void app_main(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_log_level_set("*", ESP_LOG_NONE);
    events = xEventGroupCreate();
    drained = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(events && drained ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, observe, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, observe, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(FENCE, 0, observe, NULL));
    puts("COMPARE BEGIN");
    stage("cold");
    state();
    wifi_promiscuous_filter_t filter = {0};
    TRY(filter, esp_wifi_set_promiscuous_filter(&filter));
    TRY(ctrl, esp_wifi_set_promiscuous_ctrl_filter(&filter));
    TRY(start, esp_wifi_start());
    TRY(stop, esp_wifi_stop());
    TRY(connect, esp_wifi_connect());
    TRY(disconnect, esp_wifi_disconnect());
    TRY(set_mode, esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(deinit, esp_wifi_deinit());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
#ifdef CONFIG_ESP_WIFI_NVS_ENABLED
    stage("flash");
    ESP_ERROR_CHECK(nvs_flash_init());
    TRY(init, esp_wifi_init(&cfg));
    state();
    TRY(storage, esp_wifi_set_storage(WIFI_STORAGE_FLASH));
    TRY(restore, esp_wifi_restore());
    TRY(close, esp_wifi_deinit());
#endif
    cfg.nvs_enable = 0;
    stage("init");
    TRY(first, esp_wifi_init(&cfg));
    TRY(twice, esp_wifi_init(&cfg));
    TRY(ram, esp_wifi_set_storage(WIFI_STORAGE_RAM));
    state();
    TRY(stop, esp_wifi_stop());
    TRY(sta, esp_wifi_set_mode(WIFI_MODE_STA));
    stage("sta");
    interface(WIFI_IF_STA);
    link_state();
    TRY(connect, esp_wifi_connect());
    TRY(scan, esp_wifi_scan_start(NULL, false));
    stage("sta_other");
    interface(WIFI_IF_AP);
    stage("scan");
    scan_params();
    stage("options");
    options();
    stage("ap");
    TRY(set, esp_wifi_set_mode(WIFI_MODE_AP));
    interface(WIFI_IF_AP);
    link_state();
    stage("ap_other");
    interface(WIFI_IF_STA);
    stage("both");
    TRY(set, esp_wifi_set_mode(WIFI_MODE_APSTA));
    state();
    stage("null");
    TRY(set, esp_wifi_set_mode(WIFI_MODE_NULL));
    link_state();
    stage("profile");
    profile_checks();
    stage("settings");
    settings();
    stage("stopped");
    stopped();
    stage("capture");
    capture_options();
    stage("cleanup");
    TRY(stop, esp_wifi_stop());
    TRY(deinit, esp_wifi_deinit());
    TRY(twice, esp_wifi_deinit());
    stage("after");
    state();
    radio();
    explicit_settings();
    interfaces();
    stage("done");
    puts("COMPARE END");
}
