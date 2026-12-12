#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "ads8681w.h"
#include "ads8681w_proto.h"
#include "sigcap_cal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SIGCAP_CAP_MODE_BITBANG_1SDO = 0,
    SIGCAP_CAP_MODE_SPI_1SDO     = 1,
    SIGCAP_CAP_MODE_SPI_2SDO_DIO = 2,
    SIGCAP_CAP_MODE_SPI_2SDO_LL  = 3, /* Direct spi_ll simultaneous burst for max throughput */
} sigcap_capture_mode_t;

typedef struct {
    uint16_t min_code;
    uint16_t max_code;
    double   mean_code;
    double   std_code;
    double   mean_adc_mv;
    double   rms_noise_uv;
    double   mean_eng;      /* A or V */
    double   ac_rms_eng;    /* AC RMS after subtracting mean */
    double   pk_pk_eng;
} sigcap_chan_stats_t;

typedef struct {
    sigcap_capture_mode_t mode;
    uint32_t sample_count;
    uint32_t requested_rate_hz;
    uint32_t achieved_rate_hz;
    uint32_t sclk_hz;
    uint32_t eff_osr;
    uint32_t elapsed_us;
    uint32_t dropped_samples;
    uint32_t rvs_timeouts;
    uint32_t min_period_ns;
    uint32_t max_period_ns;
    int32_t  iv_skew_ns;       /* Measured I->V CS rising edge skew in ns */
    uint16_t i_range_reg;
    uint16_t v_range_reg;
    sigcap_chan_stats_t current;
    sigcap_chan_stats_t voltage;
    bool     buffer_in_psram;
} sigcap_capture_result_t;

/**
 * @brief Allocate reusable sample buffer (PSRAM preferred, fallback internal RAM).
 */
esp_err_t sigcap_capture_init(size_t max_pairs);

/**
 * @brief Return maximum supported sample pairs in the capture buffer.
 */
size_t sigcap_capture_max_pairs(void);

/**
 * @brief Return pointer to last captured sample pairs.
 */
const sigcap_sample_pair_t *sigcap_capture_get_buffer(uint32_t *out_count);

/**
 * @brief Return mutable pointer to the backing PSRAM capture buffer for streaming reuse.
 *        Caller MUST hold sigcap_state_lock().
 */
sigcap_sample_pair_t *sigcap_capture_get_raw_buf(size_t *out_cap_pairs);

/**
 * @brief Set requested hardware oversampling ratio for subsequent LL-2SDO burst captures
 *        (0 = auto max safe OSR for requested rate_hz, 1 = disabled/raw, 2..64 = explicit).
 */
void sigcap_capture_set_osr(uint32_t osr);

/**
 * @brief Acquire a finite synchronous block of (current, voltage) pairs.
 *
 * @param rate_hz  Requested sample rate per channel (0 = run as fast as possible).
 * @param sclk_hz  SPI clock in Hz for SPI modes (ignored in bit-bang mode).
 */
esp_err_t sigcap_capture_run(ads8681w_t *adc_i, ads8681w_t *adc_v,
                             const sigcap_cal_t *cal,
                             sigcap_capture_mode_t mode,
                             uint32_t count,
                             uint32_t rate_hz,
                             uint32_t sclk_hz,
                             sigcap_capture_result_t *res);

/**
 * @brief Print human-readable capture summary & statistics.
 */
void sigcap_capture_print_summary(const sigcap_capture_result_t *res, const sigcap_cal_t *cal);

/**
 * @brief Export last capture as CSV with metadata comments over stdout (USB console).
 */
esp_err_t sigcap_capture_export_csv(const sigcap_capture_result_t *res, const sigcap_cal_t *cal);

/**
 * @brief Export last capture as base64-wrapped framed binary (sigcap_bin_header_t + payload + CRC32).
 */
esp_err_t sigcap_capture_export_b64(const sigcap_capture_result_t *res, const sigcap_cal_t *cal);

const char *sigcap_capture_mode_name(sigcap_capture_mode_t mode);

#ifdef __cplusplus
}
#endif
