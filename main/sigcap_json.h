#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "ads8681w.h"
#include "sigcap_cal.h"
#include "sigcap_capture.h"
#include "sigcap_selftest.h"
#include "sigcap_wifi.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Build unified JSON objects shared by both USB WebSerial (`api ...`) and Wi-Fi HTTP (`/api/...`).
 *        Caller owns the returned cJSON* and must call cJSON_Delete().
 */
cJSON *sigcap_json_telemetry(void);
cJSON *sigcap_json_status(void);
cJSON *sigcap_json_wifi_status(void);
cJSON *sigcap_json_wifi_scan(const sigcap_wifi_ap_t *list, size_t count);
cJSON *sigcap_json_adc_regs(const ads8681w_regs_t *i_regs, const ads8681w_regs_t *v_regs);
cJSON *sigcap_json_cal(const sigcap_cal_t *cal);
cJSON *sigcap_json_capture_summary(const sigcap_capture_result_t *res, uint32_t capture_id);
cJSON *sigcap_json_selftest(const sigcap_selftest_summary_t *sum);
cJSON *sigcap_json_error(const char *code, const char *message);

/**
 * @brief Print a cJSON object wrapped in BEGIN_JSON / END_JSON delimiters to stdout (USB WebSerial).
 */
void sigcap_json_print_framed(cJSON *obj);

#ifdef __cplusplus
}
#endif
