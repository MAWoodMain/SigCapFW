#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SIGCAP_WIFI_MAX_SCAN_RESULTS 20

typedef struct {
    char   ssid[33];
    char   password[65];
    char   hostname[32];    /* Default: "sigcap-xxxx" from last 2 MAC bytes */
    bool   autoconnect;     /* Auto-connect STA on boot if ssid is non-empty */
    int8_t tx_power_dbm;    /* 8..20 dBm; default 13 dBm to limit USB 5V droop */
} sigcap_wifi_cfg_t;

typedef struct {
    bool     active;
    char     mode[8];       /* "off", "sta", "ap" */
    bool     connected;
    bool     connecting;
    bool     has_password;
    bool     autoconnect;
    char     ssid[33];
    char     hostname[32];
    char     mdns_name[48]; /* "<hostname>.local" */
    char     ip[16];
    char     netmask[16];
    char     gw[16];
    int8_t   rssi;
    uint8_t  channel;
    int8_t   tx_power_dbm;
    int      last_disconnect_reason;
    bool     http_running;
    uint16_t http_port;
} sigcap_wifi_status_t;

typedef struct {
    char    ssid[33];
    uint8_t channel;
    int8_t  rssi;
    uint8_t authmode;
} sigcap_wifi_ap_t;

esp_err_t sigcap_wifi_init_boot(void);
esp_err_t sigcap_wifi_cfg_load(sigcap_wifi_cfg_t *cfg);
esp_err_t sigcap_wifi_cfg_save(const sigcap_wifi_cfg_t *cfg);
esp_err_t sigcap_wifi_cfg_clear(void);
void      sigcap_wifi_get_status(sigcap_wifi_status_t *out);
esp_err_t sigcap_wifi_scan(sigcap_wifi_ap_t *out_list, size_t max_items, size_t *out_count);
esp_err_t sigcap_wifi_scan_once(void);
esp_err_t sigcap_wifi_start_sta(const char *ssid, const char *password,
                                bool wait_connect, uint32_t timeout_ms);
esp_err_t sigcap_wifi_start_ap(const char *ssid, const char *password);
esp_err_t sigcap_wifi_reconnect_async(uint32_t delay_ms);
esp_err_t sigcap_wifi_stop(void);
bool      sigcap_wifi_is_active(void);
const char *sigcap_wifi_auth_str(uint8_t authmode);

#ifdef __cplusplus
}
#endif
