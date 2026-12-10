#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "ads8681w.h"
#include "sigcap_cal.h"
#include "sigcap_capture.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize shared hardware mutex and register ADC/calibration instances.
 */
esp_err_t sigcap_state_init(ads8681w_t *adc_i, ads8681w_t *adc_v, sigcap_cal_t *cal);

/**
 * @brief Acquire exclusive access to ADCs, calibration, and PSRAM capture buffer.
 */
bool sigcap_state_lock(uint32_t timeout_ms);
void sigcap_state_unlock(void);

ads8681w_t   *sigcap_state_adc_i(void);
ads8681w_t   *sigcap_state_adc_v(void);
sigcap_cal_t *sigcap_state_cal(void);

/**
 * @brief Run a mutex-protected capture, executing high-rate bursts pinned to Core 1
 *        so Wi-Fi / TCP/IP on Core 0 do not disturb sampling timing.
 */
esp_err_t sigcap_state_capture(sigcap_capture_mode_t mode,
                               uint32_t count,
                               uint32_t rate_hz,
                               uint32_t sclk_hz,
                               sigcap_capture_result_t *out_res,
                               uint32_t *out_capture_id);

/**
 * @brief Retrieve metadata of the last completed capture (returns false if none yet).
 */
bool sigcap_state_get_last_capture(sigcap_capture_result_t *out_res, uint32_t *out_capture_id);

/**
 * @brief Build a populated sigcap_bin_header_t for the current PSRAM capture buffer.
 *        Caller should hold sigcap_state_lock().
 */
esp_err_t sigcap_state_build_bin_header(sigcap_bin_header_t *hdr,
                                        const sigcap_sample_pair_t **out_pairs,
                                        uint32_t *out_count);

#ifdef __cplusplus
}
#endif
