#include "sigcap_wifi.h"
#include "sigcap_board.h"
#include "sigcap_capture.h"
#include "sigcap_platform.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

static const char *TAG = "sigcap_wifi";

static ads8681w_t *s_adc_i = NULL;
static ads8681w_t *s_adc_v = NULL;
static sigcap_cal_t *s_cal = NULL;

static bool s_netif_inited = false;
static bool s_wifi_active = false;
static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif = NULL;
static httpd_handle_t s_httpd = NULL;
static EventGroupHandle_t s_ev = NULL;

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

void sigcap_wifi_bind(ads8681w_t *adc_i, ads8681w_t *adc_v, sigcap_cal_t *cal)
{
    s_adc_i = adc_i;
    s_adc_v = adc_v;
    s_cal   = cal;
}

bool sigcap_wifi_is_active(void)
{
    return s_wifi_active;
}

static esp_err_t ensure_netif_and_loop(void)
{
    if (s_netif_inited) return ESP_OK;
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif  = esp_netif_create_default_wifi_ap();
    s_ev = xEventGroupCreate();
    s_netif_inited = true;
    return ESP_OK;
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_ev) xEventGroupSetBits(s_ev, WIFI_FAIL_BIT);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        printf("Wi-Fi STA IP: " IPSTR "\n", IP2STR(&ev->ip_info.ip));
        if (s_ev) xEventGroupSetBits(s_ev, WIFI_CONNECTED_BIT);
    }
}

/* HTTP GET /status -> JSON board & platform telemetry */
static esp_err_t http_status_handler(httpd_req_t *req)
{
    sigcap_platform_info_t info;
    sigcap_platform_get_info(&info);

    char resp[512];
    int len = snprintf(resp, sizeof(resp),
                       "{\"board\":\"%s\",\"rev\":\"%s\",\"fw\":\"%s\",\"idf\":\"%s\","
                       "\"chip_rev\":\"v%u.%u\",\"cpu_mhz\":%" PRIu32 ","
                       "\"flash_bytes\":%" PRIu32 ",\"psram_bytes\":%u,"
                       "\"free_internal\":%u,\"free_psram\":%u,"
                       "\"power_source\":\"%s\",\"temp_c\":%.1f}\n",
                       SIGCAP_BOARD_NAME, SIGCAP_BOARD_REV, SIGCAP_FW_VERSION, esp_get_idf_version(),
                       info.chip_rev / 100u, info.chip_rev % 100u, info.cpu_freq_mhz,
                       info.flash_bytes, (unsigned)info.psram_bytes,
                       (unsigned)info.free_internal_bytes, (unsigned)info.free_psram_bytes,
                       info.pwr_mux_st == 0 ? "USB" : "IRM",
                       info.temp_valid ? info.temp_celsius : -999.0f);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp, len);
}

/* HTTP GET /capture?n=1024&rate=10000 -> JSON summary of a fresh capture */
static esp_err_t http_capture_handler(httpd_req_t *req)
{
    if (!s_adc_i || !s_adc_v || !s_cal) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "ADCs not bound");
    }

    uint32_t count = 1024;
    uint32_t rate  = 10000;
    char q[64] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char val[16];
        if (httpd_query_key_value(q, "n", val, sizeof(val)) == ESP_OK) {
            uint32_t v = (uint32_t)strtoul(val, NULL, 10);
            if (v > 0 && v <= sigcap_capture_max_pairs()) count = v;
        }
        if (httpd_query_key_value(q, "rate", val, sizeof(val)) == ESP_OK) {
            rate = (uint32_t)strtoul(val, NULL, 10);
        }
    }

    sigcap_capture_result_t r;
    esp_err_t err = sigcap_capture_run(s_adc_i, s_adc_v, s_cal,
                                       SIGCAP_CAP_MODE_SPI_2SDO_DIO, count, rate, 20000000, &r);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    }

    char resp[512];
    int len = snprintf(resp, sizeof(resp),
                       "{\"mode\":\"%s\",\"count\":%" PRIu32 ",\"req_hz\":%" PRIu32 ","
                       "\"ach_hz\":%" PRIu32 ",\"dropped\":%" PRIu32 ",\"skew_ns\":%" PRId32 ","
                       "\"i_mean_a\":%.5f,\"i_ac_rms_a\":%.5f,\"i_mean_mv\":%.3f,"
                       "\"v_mean_v\":%.3f,\"v_ac_rms_v\":%.3f,\"v_mean_mv\":%.3f}\n",
                       sigcap_capture_mode_name(r.mode), r.sample_count, r.requested_rate_hz,
                       r.achieved_rate_hz, r.dropped_samples, r.iv_skew_ns,
                       r.current.mean_eng, r.current.ac_rms_eng, r.current.mean_adc_mv,
                       r.voltage.mean_eng, r.voltage.ac_rms_eng, r.voltage.mean_adc_mv);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp, len);
}

static esp_err_t start_http_server(void)
{
    if (s_httpd) return ESP_OK;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) return err;

    httpd_uri_t u_status = {.uri = "/status", .method = HTTP_GET, .handler = http_status_handler};
    httpd_uri_t u_cap    = {.uri = "/capture", .method = HTTP_GET, .handler = http_capture_handler};
    httpd_register_uri_handler(s_httpd, &u_status);
    httpd_register_uri_handler(s_httpd, &u_cap);
    return ESP_OK;
}

esp_err_t sigcap_wifi_stop(void)
{
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    if (s_wifi_active) {
        esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler);
        esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler);
        esp_wifi_stop();
        esp_wifi_deinit();
        s_wifi_active = false;
    }
    return ESP_OK;
}

esp_err_t sigcap_wifi_scan_once(void)
{
    sigcap_wifi_stop();
    esp_err_t err = ensure_netif_and_loop();
    if (err != ESP_OK) return err;

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wcfg);
    if (err != ESP_OK) return err;
    s_wifi_active = true;

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err != ESP_OK) {
        sigcap_wifi_stop();
        return err;
    }

    wifi_scan_config_t scfg = {0};
    scfg.show_hidden = false;
    printf("Scanning 2.4 GHz Wi-Fi networks...\n");
    err = esp_wifi_scan_start(&scfg, true);
    if (err == ESP_OK) {
        uint16_t count = 0;
        esp_wifi_scan_get_ap_num(&count);
        uint16_t show = count > 15 ? 15 : count;
        wifi_ap_record_t *list = calloc(show ? show : 1, sizeof(wifi_ap_record_t));
        if (list && show > 0) {
            esp_wifi_scan_get_ap_records(&show, list);
            printf("Found %u AP(s) (showing top %u):\n", count, show);
            printf("  %-32s | Ch | RSSI\n", "SSID");
            for (uint16_t i = 0; i < show; ++i) {
                printf("  %-32s | %2u | %4d dBm\n",
                       (const char *)list[i].ssid, list[i].primary, list[i].rssi);
            }
        } else {
            printf("Found %u AP(s).\n", count);
        }
        free(list);
    }

    sigcap_wifi_stop();
    printf("Wi-Fi powered back off cleanly.\n");
    return err;
}

esp_err_t sigcap_wifi_start_ap(const char *ssid, const char *password)
{
    sigcap_wifi_stop();
    esp_err_t err = ensure_netif_and_loop();
    if (err != ESP_OK) return err;

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wcfg);
    if (err != ESP_OK) return err;
    s_wifi_active = true;

    wifi_config_t ap = {0};
    const char *use_ssid = (ssid && ssid[0]) ? ssid : "SigCap-REV-A";
    strncpy((char *)ap.ap.ssid, use_ssid, sizeof(ap.ap.ssid) - 1);
    ap.ap.ssid_len = (uint8_t)strlen((char *)ap.ap.ssid);
    ap.ap.channel = 6;
    ap.ap.max_connection = 2;
    if (password && strlen(password) >= 8) {
        strncpy((char *)ap.ap.password, password, sizeof(ap.ap.password) - 1);
        ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        ap.ap.authmode = WIFI_AUTH_OPEN;
    }

    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err == ESP_OK) err = start_http_server();
    if (err != ESP_OK) {
        sigcap_wifi_stop();
        return err;
    }

    printf("Wi-Fi SoftAP active: SSID='%s' IP=192.168.4.1\n", use_ssid);
    printf("  HTTP endpoints: http://192.168.4.1/status  http://192.168.4.1/capture?n=1024&rate=10000\n");
    return ESP_OK;
}

esp_err_t sigcap_wifi_start_sta(const char *ssid, const char *password)
{
    if (!ssid || !ssid[0]) return ESP_ERR_INVALID_ARG;
    sigcap_wifi_stop();
    esp_err_t err = ensure_netif_and_loop();
    if (err != ESP_OK) return err;

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wcfg);
    if (err != ESP_OK) return err;
    s_wifi_active = true;

    xEventGroupClearBits(s_ev, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL);

    wifi_config_t sta = {0};
    strncpy((char *)sta.sta.ssid, ssid, sizeof(sta.sta.ssid) - 1);
    if (password) {
        strncpy((char *)sta.sta.password, password, sizeof(sta.sta.password) - 1);
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_STA, &sta);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err == ESP_OK) err = esp_wifi_connect();
    if (err != ESP_OK) {
        sigcap_wifi_stop();
        return err;
    }

    printf("Connecting to Wi-Fi SSID '%s'...\n", ssid);
    EventBits_t bits = xEventGroupWaitBits(s_ev, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                           pdFALSE, pdFALSE, pdMS_TO_TICKS(15000));
    if (bits & WIFI_CONNECTED_BIT) {
        start_http_server();
        printf("Connected! HTTP endpoints: /status and /capture?n=1024&rate=10000\n");
        return ESP_OK;
    }

    ESP_LOGE(TAG, "Failed to connect to '%s'", ssid);
    sigcap_wifi_stop();
    return ESP_ERR_TIMEOUT;
}
