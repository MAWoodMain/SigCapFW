#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "ads8681w.h"
#include "sigcap_cal.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Bind ADC/cal pointers so optional Wi-Fi HTTP server can serve live telemetry.
 *        Does NOT initialize or power on Wi-Fi.
 */
void sigcap_wifi_bind(ads8681w_t *adc_i, ads8681w_t *adc_v, sigcap_cal_t *cal);

/**
 * @brief One-shot Wi-Fi 2.4 GHz scan to verify RF front-end/antenna, then shuts Wi-Fi off.
 */
esp_err_t sigcap_wifi_scan_once(void);

/**
 * @brief Start SoftAP (default SSID "SigCap-REV-A") + HTTP JSON/CSV endpoint on port 80.
 */
esp_err_t sigcap_wifi_start_ap(const char *ssid, const char *password);

/**
 * @brief Connect to an existing Wi-Fi network + start HTTP endpoint on port 80.
 */
esp_err_t sigcap_wifi_start_sta(const char *ssid, const char *password);

/**
 * @brief Stop HTTP server and completely power down Wi-Fi.
 */
esp_err_t sigcap_wifi_stop(void);

bool sigcap_wifi_is_active(void);

#ifdef __cplusplus
}
#endif
