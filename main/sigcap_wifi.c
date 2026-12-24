#include "sigcap_wifi.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "mdns.h"
#include "nvs.h"
#include "sigcap_board.h"
#include "sigcap_http.h"
#include "sigcap_recovery.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "sigcap_wifi";

#define WIFI_NVS_NS         "sigcap_wifi"
#define WIFI_CONNECTED_BIT  BIT0
#define WIFI_FAIL_BIT       BIT1
#define WIFI_FOREGROUND_ATTEMPTS 5u

static bool s_netif_inited = false;
static bool s_wifi_inited  = false;
static bool s_mdns_inited  = false;
static bool s_is_ap        = false;
static atomic_bool s_connected = false;
static atomic_bool s_connecting = false;
static atomic_bool s_want_sta = false;
static atomic_uint s_retry_count = 0;
static atomic_bool retry_pending = false;
static esp_timer_handle_t retry_timer;
static ESP_EVENT_DEFINE_BASE(STATION_RETRY);
static atomic_int s_last_reason = 0;

static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif  = NULL;
static EventGroupHandle_t s_ev  = NULL;
static esp_timer_handle_t s_reconn_timer = NULL;

static sigcap_wifi_cfg_t s_cfg;
static char s_active_ssid[33] = {0};

static void default_hostname(char out[32])
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(out, 32, "sigcap-%02x%02x", mac[4], mac[5]);
}

static void set_cfg_defaults(sigcap_wifi_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    default_hostname(cfg->hostname);
    cfg->autoconnect  = false;
    cfg->tx_power_dbm = 13; /* 13 dBm conservative default on USB power */
}

const char *sigcap_wifi_auth_str(uint8_t authmode)
{
    switch ((wifi_auth_mode_t)authmode) {
        case WIFI_AUTH_OPEN:            return "OPEN";
        case WIFI_AUTH_WEP:             return "WEP";
        case WIFI_AUTH_WPA_PSK:         return "WPA";
        case WIFI_AUTH_WPA2_PSK:        return "WPA2";
        case WIFI_AUTH_WPA_WPA2_PSK:    return "WPA/WPA2";
        case WIFI_AUTH_WPA3_PSK:        return "WPA3";
        case WIFI_AUTH_WPA2_WPA3_PSK:   return "WPA2/WPA3";
        default:                        return "OTHER";
    }
}

esp_err_t sigcap_wifi_cfg_load(sigcap_wifi_cfg_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    set_cfg_defaults(cfg);

    nvs_handle_t h;
    esp_err_t err = nvs_open(WIFI_NVS_NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) return err;

    size_t len = sizeof(cfg->ssid);
    nvs_get_str(h, "ssid", cfg->ssid, &len);

    len = sizeof(cfg->password);
    nvs_get_str(h, "pass", cfg->password, &len);

    char host[32] = {0};
    len = sizeof(host);
    if (nvs_get_str(h, "host", host, &len) == ESP_OK && host[0] != '\0') {
        strncpy(cfg->hostname, host, sizeof(cfg->hostname) - 1);
    }

    uint8_t ac = 0;
    if (nvs_get_u8(h, "autoconn", &ac) == ESP_OK) {
        cfg->autoconnect = (ac != 0);
    }

    int8_t txp = 13;
    if (nvs_get_i8(h, "tx_dbm", &txp) == ESP_OK && txp >= 8 && txp <= 20) {
        cfg->tx_power_dbm = txp;
    }

    nvs_close(h);
    return ESP_OK;
}

esp_err_t sigcap_wifi_cfg_save(const sigcap_wifi_cfg_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;

    nvs_handle_t h;
    esp_err_t err = nvs_open(WIFI_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    int8_t txp = cfg->tx_power_dbm;
    if (txp < 8) txp = 8;
    if (txp > 20) txp = 20;

    char host[32];
    if (cfg->hostname[0] != '\0') {
        strncpy(host, cfg->hostname, sizeof(host) - 1);
        host[sizeof(host) - 1] = '\0';
    } else {
        default_hostname(host);
    }

    if ((err = nvs_set_str(h, "ssid", cfg->ssid)) != ESP_OK) goto out;
    if ((err = nvs_set_str(h, "pass", cfg->password)) != ESP_OK) goto out;
    if ((err = nvs_set_str(h, "host", host)) != ESP_OK) goto out;
    if ((err = nvs_set_u8(h, "autoconn", cfg->autoconnect ? 1 : 0)) != ESP_OK) goto out;
    if ((err = nvs_set_i8(h, "tx_dbm", txp)) != ESP_OK) goto out;
    err = nvs_commit(h);
    if (err == ESP_OK) {
        s_cfg = *cfg;
        strncpy(s_cfg.hostname, host, sizeof(s_cfg.hostname) - 1);
        s_cfg.tx_power_dbm = txp;
    }

out:
    nvs_close(h);
    return err;
}

esp_err_t sigcap_wifi_cfg_clear(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(WIFI_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    set_cfg_defaults(&s_cfg);
    return ESP_OK;
}

static void stop_mdns(void)
{
    if (s_mdns_inited) {
        mdns_free();
        s_mdns_inited = false;
    }
}

static void start_mdns(void)
{
    stop_mdns();
    if (mdns_init() != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed");
        return;
    }
    s_mdns_inited = true;
    mdns_hostname_set(s_cfg.hostname);
    mdns_instance_name_set("SigCap REV A");

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    mdns_txt_item_t txt[] = {
        {"board", SIGCAP_BOARD_NAME},
        {"rev",   SIGCAP_BOARD_REV},
        {"fw",    SIGCAP_FW_VERSION},
        {"mac",   mac_str},
    };
    mdns_service_add("SigCap HTTP API", "_http", "_tcp", 80, txt, 4);
    mdns_service_add("SigCap Device",   "_sigcap", "_tcp", 80, txt, 4);
    ESP_LOGI(TAG, "mDNS active: http://%s.local", s_cfg.hostname);
}

static void cancel_retry(void)
{
    atomic_store(&retry_pending, false);
    if (retry_timer)
    {
        esp_timer_stop(retry_timer);
    }
    s_retry_count = 0;
}

/* Leave driver operations on the Wi-Fi event loop, away from the ADC timer callback. */
static void retry_due(void *arg)
{
    (void)arg;
    if (retry_pending && esp_event_post(STATION_RETRY, 0, NULL, 0, 0) != ESP_OK)
    {
        esp_timer_start_once(retry_timer, 1000000ULL);
    }
}

static void schedule_retry(void)
{
    if (!s_want_sta || s_connected || atomic_exchange(&retry_pending, true))
    {
        return;
    }
    unsigned attempts = s_retry_count;
    if (attempts < 7u)
    {
        ++attempts;
        s_retry_count = attempts;
    }
    if (attempts == WIFI_FOREGROUND_ATTEMPTS)
    {
        /* Bound synchronous provisioning without abandoning unattended stations. */
        xEventGroupSetBits(s_ev, WIFI_FAIL_BIT);
    }
    const uint32_t seconds = wifi_retry_seconds(attempts);
    ESP_LOGW(TAG, "Station disconnected (reason=%d), retry in %u s", (int)s_last_reason, (unsigned)seconds);
    esp_timer_stop(retry_timer);
    if (esp_timer_start_once(retry_timer, seconds * 1000000ULL) != ESP_OK)
    {
        retry_pending = false;
        ESP_LOGE(TAG, "Cannot arm station retry");
    }
}

static void connect_station(void)
{
    if (s_want_sta && !s_connected)
    {
        s_connecting = true;
        if (esp_wifi_connect() != ESP_OK)
        {
            s_connecting = false;
            schedule_retry();
        }
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == STATION_RETRY)
    {
        if (atomic_exchange(&retry_pending, false))
        {
            connect_station();
        }
    }
    else if (base == WIFI_EVENT)
    {
        if (id == WIFI_EVENT_STA_START)
        {
            cancel_retry();
            connect_station();
        }
        else if (id == WIFI_EVENT_STA_DISCONNECTED && s_want_sta)
        {
            const wifi_event_sta_disconnected_t *ev = data;
            s_last_reason = ev ? ev->reason : 0;
            s_connected = false;
            s_connecting = false;
            xEventGroupClearBits(s_ev, WIFI_CONNECTED_BIT);
            schedule_retry();
        }
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && s_want_sta)
    {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        s_connected = true;
        s_connecting = false;
        cancel_retry();
        xEventGroupClearBits(s_ev, WIFI_FAIL_BIT);
        ESP_LOGI(TAG, "STA IP: " IPSTR " (http://%s.local)", IP2STR(&ev->ip_info.ip), s_cfg.hostname);
        start_mdns();
        sigcap_http_start();
        if (s_ev) xEventGroupSetBits(s_ev, WIFI_CONNECTED_BIT);
    }
}

static esp_err_t ensure_netif_and_loop(void)
{
    if (s_netif_inited) return ESP_OK;
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;

    const esp_timer_create_args_t timer_args = {.callback = retry_due, .name = "sta_retry"};
    err = esp_timer_create(&timer_args, &retry_timer);
    if (err != ESP_OK)
    {
        return err;
    }
    err = esp_event_handler_register(STATION_RETRY, 0, wifi_event_handler, NULL);
    if (err != ESP_OK)
    {
        esp_timer_delete(retry_timer);
        retry_timer = NULL;
        return err;
    }
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif  = esp_netif_create_default_wifi_ap();
    s_ev = xEventGroupCreate();

    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL);
    s_netif_inited = true;
    return ESP_OK;
}

static esp_err_t ensure_wifi_driver(void)
{
    esp_err_t err = ensure_netif_and_loop();
    if (err != ESP_OK) return err;
    if (s_wifi_inited) return ESP_OK;

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wcfg);
    if (err != ESP_OK) return err;
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    s_wifi_inited = true;
    return ESP_OK;
}

static void apply_tx_power(void)
{
    int8_t qdbm = (int8_t)(s_cfg.tx_power_dbm * 4);
    if (qdbm < 8) qdbm = 8;
    if (qdbm > 80) qdbm = 80;
    esp_wifi_set_max_tx_power(qdbm);
}

bool sigcap_wifi_is_active(void)
{
    return s_wifi_inited;
}

esp_err_t sigcap_wifi_stop(void)
{
    s_want_sta   = false;
    cancel_retry();
    if (s_reconn_timer)
    {
        esp_timer_stop(s_reconn_timer);
    }
    s_connected  = false;
    s_connecting = false;
    s_is_ap      = false;
    s_active_ssid[0] = '\0';

    sigcap_http_stop();
    stop_mdns();

    if (s_wifi_inited) {
        esp_wifi_disconnect();
        esp_wifi_stop();
        esp_wifi_deinit();
        s_wifi_inited = false;
    }
    return ESP_OK;
}

esp_err_t sigcap_wifi_start_sta(const char *ssid, const char *password,
                                bool wait_connect, uint32_t timeout_ms)
{
    if (!ssid || !ssid[0]) return ESP_ERR_INVALID_ARG;

    sigcap_wifi_stop();
    esp_err_t err = ensure_wifi_driver();
    if (err != ESP_OK) return err;

    if (s_sta_netif && s_cfg.hostname[0]) {
        esp_netif_set_hostname(s_sta_netif, s_cfg.hostname);
    }

    wifi_config_t sta = {0};
    strncpy((char *)sta.sta.ssid, ssid, sizeof(sta.sta.ssid) - 1);
    if (password && password[0]) {
        strncpy((char *)sta.sta.password, password, sizeof(sta.sta.password) - 1);
    }
    sta.sta.threshold.authmode = (password && password[0]) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    sta.sta.pmf_cfg.capable = true;
    sta.sta.pmf_cfg.required = false;

    strncpy(s_active_ssid, ssid, sizeof(s_active_ssid) - 1);
    s_is_ap = false;
    s_want_sta = true;
    s_retry_count = 0;
    s_last_reason = 0;
    xEventGroupClearBits(s_ev, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_STA, &sta);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err == ESP_OK) {
        apply_tx_power();
        esp_wifi_set_ps(WIFI_PS_NONE);
    }
    if (err != ESP_OK) {
        sigcap_wifi_stop();
        return err;
    }

    if (!wait_connect) {
        return ESP_OK;
    }

    EventBits_t bits = xEventGroupWaitBits(s_ev, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                           pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    if (bits & WIFI_CONNECTED_BIT) {
        return ESP_OK;
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t sigcap_wifi_start_ap(const char *ssid, const char *password)
{
    sigcap_wifi_stop();
    esp_err_t err = ensure_wifi_driver();
    if (err != ESP_OK) return err;

    wifi_config_t ap = {0};
    const char *use_ssid = (ssid && ssid[0]) ? ssid : s_cfg.hostname;
    strncpy((char *)ap.ap.ssid, use_ssid, sizeof(ap.ap.ssid) - 1);
    ap.ap.ssid_len = (uint8_t)strlen((char *)ap.ap.ssid);
    ap.ap.channel = 6;
    ap.ap.max_connection = 4;
    if (password && strlen(password) >= 8) {
        strncpy((char *)ap.ap.password, password, sizeof(ap.ap.password) - 1);
        ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        ap.ap.authmode = WIFI_AUTH_OPEN;
    }

    strncpy(s_active_ssid, use_ssid, sizeof(s_active_ssid) - 1);
    s_is_ap = true;
    s_want_sta = false;
    s_connected = true;

    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err == ESP_OK) {
        apply_tx_power();
        start_mdns();
        err = sigcap_http_start();
    }
    if (err != ESP_OK) {
        sigcap_wifi_stop();
        return err;
    }
    return ESP_OK;
}

static void reconn_timer_cb(void *arg)
{
    (void)arg;
    if (s_cfg.ssid[0] != '\0') {
        sigcap_wifi_start_sta(s_cfg.ssid, s_cfg.password, false, 0);
    } else {
        sigcap_wifi_stop();
    }
}

esp_err_t sigcap_wifi_reconnect_async(uint32_t delay_ms)
{
    if (!s_reconn_timer) {
        esp_timer_create_args_t args = {
            .callback = reconn_timer_cb,
            .name = "wifi_reconn",
        };
        esp_err_t err = esp_timer_create(&args, &s_reconn_timer);
        if (err != ESP_OK) return err;
    }
    esp_timer_stop(s_reconn_timer);
    return esp_timer_start_once(s_reconn_timer, (uint64_t)delay_ms * 1000ULL);
}

esp_err_t sigcap_wifi_init_boot(void)
{
    sigcap_wifi_cfg_load(&s_cfg);
    if (s_cfg.autoconnect && s_cfg.ssid[0] != '\0') {
        ESP_LOGI(TAG, "Auto-connecting Wi-Fi STA to '%s' (tx=%d dBm, host=%s.local)...",
                 s_cfg.ssid, s_cfg.tx_power_dbm, s_cfg.hostname);
        return sigcap_wifi_start_sta(s_cfg.ssid, s_cfg.password, false, 0);
    }
    ESP_LOGI(TAG, "Wi-Fi disabled at boot (configure via USB 'api wifi set' or 'wifi sta')");
    return ESP_OK;
}

esp_err_t sigcap_wifi_scan(sigcap_wifi_ap_t *out_list, size_t max_items, size_t *out_count)
{
    if (!out_list || max_items == 0 || !out_count) return ESP_ERR_INVALID_ARG;
    *out_count = 0;

    bool started_temp = false;
    if (!s_wifi_inited) {
        esp_err_t err = ensure_wifi_driver();
        if (err != ESP_OK) return err;
        s_want_sta = false;
        err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) err = esp_wifi_start();
        if (err != ESP_OK) {
            sigcap_wifi_stop();
            return err;
        }
        apply_tx_power();
        started_temp = true;
    } else if (s_is_ap) {
        esp_wifi_set_mode(WIFI_MODE_APSTA);
    }

    wifi_scan_config_t scfg = {0};
    scfg.show_hidden = false;
    esp_err_t err = esp_wifi_scan_start(&scfg, true);
    if (err == ESP_OK) {
        uint16_t total = 0;
        esp_wifi_scan_get_ap_num(&total);
        uint16_t want = (total > max_items) ? (uint16_t)max_items : total;
        if (want > 0) {
            wifi_ap_record_t *recs = calloc(want, sizeof(wifi_ap_record_t));
            if (recs) {
                if (esp_wifi_scan_get_ap_records(&want, recs) == ESP_OK) {
                    for (uint16_t i = 0; i < want; ++i) {
                        memset(&out_list[i], 0, sizeof(out_list[i]));
                        strncpy(out_list[i].ssid, (const char *)recs[i].ssid, sizeof(out_list[i].ssid) - 1);
                        out_list[i].channel  = recs[i].primary;
                        out_list[i].rssi     = recs[i].rssi;
                        out_list[i].authmode = (uint8_t)recs[i].authmode;
                    }
                    *out_count = want;
                }
                free(recs);
            }
        }
    }

    if (started_temp) {
        sigcap_wifi_stop();
    } else if (s_is_ap) {
        esp_wifi_set_mode(WIFI_MODE_AP);
    }
    return err;
}

esp_err_t sigcap_wifi_scan_once(void)
{
    sigcap_wifi_ap_t list[SIGCAP_WIFI_MAX_SCAN_RESULTS];
    size_t count = 0;
    printf("Scanning 2.4 GHz Wi-Fi networks...\n");
    esp_err_t err = sigcap_wifi_scan(list, SIGCAP_WIFI_MAX_SCAN_RESULTS, &count);
    if (err != ESP_OK) {
        printf("Wi-Fi scan failed: %s\n", esp_err_to_name(err));
        return err;
    }
    printf("Found %u AP(s):\n", (unsigned)count);
    printf("  %-32s | Ch | RSSI | Auth\n", "SSID");
    for (size_t i = 0; i < count; ++i) {
        printf("  %-32s | %2u | %4d | %s\n",
               list[i].ssid, list[i].channel, list[i].rssi, sigcap_wifi_auth_str(list[i].authmode));
    }
    return ESP_OK;
}

void sigcap_wifi_get_status(sigcap_wifi_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    out->active       = s_wifi_inited;
    out->connected    = s_connected;
    out->connecting   = s_connecting;
    out->has_password = (s_cfg.password[0] != '\0');
    out->autoconnect  = s_cfg.autoconnect;
    out->tx_power_dbm = s_cfg.tx_power_dbm;
    out->last_disconnect_reason = s_last_reason;
    out->http_running = sigcap_http_is_running();
    out->http_port    = out->http_running ? 80 : 0;

    strncpy(out->hostname, s_cfg.hostname, sizeof(out->hostname) - 1);
    snprintf(out->mdns_name, sizeof(out->mdns_name), "%s.local", s_cfg.hostname);

    if (!s_wifi_inited) {
        strcpy(out->mode, "off");
        strncpy(out->ssid, s_cfg.ssid, sizeof(out->ssid) - 1);
        strcpy(out->ip, "0.0.0.0");
        strcpy(out->netmask, "0.0.0.0");
        strcpy(out->gw, "0.0.0.0");
        return;
    }

    strncpy(out->ssid, s_active_ssid[0] ? s_active_ssid : s_cfg.ssid, sizeof(out->ssid) - 1);

    if (s_is_ap) {
        strcpy(out->mode, "ap");
        esp_netif_ip_info_t ip = {0};
        if (s_ap_netif && esp_netif_get_ip_info(s_ap_netif, &ip) == ESP_OK) {
            snprintf(out->ip, sizeof(out->ip), IPSTR, IP2STR(&ip.ip));
            snprintf(out->netmask, sizeof(out->netmask), IPSTR, IP2STR(&ip.netmask));
            snprintf(out->gw, sizeof(out->gw), IPSTR, IP2STR(&ip.gw));
        }
        out->channel = 6;
    } else {
        strcpy(out->mode, "sta");
        esp_netif_ip_info_t ip = {0};
        if (s_connected && s_sta_netif && esp_netif_get_ip_info(s_sta_netif, &ip) == ESP_OK) {
            snprintf(out->ip, sizeof(out->ip), IPSTR, IP2STR(&ip.ip));
            snprintf(out->netmask, sizeof(out->netmask), IPSTR, IP2STR(&ip.netmask));
            snprintf(out->gw, sizeof(out->gw), IPSTR, IP2STR(&ip.gw));
        } else {
            strcpy(out->ip, "0.0.0.0");
            strcpy(out->netmask, "0.0.0.0");
            strcpy(out->gw, "0.0.0.0");
        }
        wifi_ap_record_t ap = {0};
        if (s_connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            out->rssi    = ap.rssi;
            out->channel = ap.primary;
        }
    }
}
