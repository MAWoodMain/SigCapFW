#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ads8681w.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Opaque handle for a Core-1 gptimer-paced continuous dual-ADC ring stream.
 */
typedef struct sigcap_stream_ctx sigcap_stream_ctx_t;

/**
 * @brief Start gapless continuous simultaneous sampling on Core 1 into an internal-RAM ring buffer.
 *
 * Caller MUST hold sigcap_state_lock() for the entire lifetime of the stream.
 *
 * @param adc_i       Current ADC (U7)
 * @param adc_v       Voltage ADC (U8)
 * @param rate_hz     Requested output sample rate per channel (500..160000 Hz)
 * @param sclk_hz     SPI clock in Hz (10..26.7 MHz; default 26.7 MHz)
 * @param osr         Hardware oversampling ratio per output sample (0 = auto, 1 = off, 2..64 = explicit)
 * @param out_ctx     Receives allocated stream handle on ESP_OK
 * @param out_eff_hz  Optional: receives exact timer-quantized sample rate (Hz)
 * @param out_eff_osr Optional: receives effective oversampling ratio actually applied
 */
esp_err_t sigcap_stream_start(ads8681w_t *adc_i,
                              ads8681w_t *adc_v,
                              uint32_t rate_hz,
                              uint32_t sclk_hz,
                              uint32_t osr,
                              sigcap_stream_ctx_t **out_ctx,
                              uint32_t *out_eff_hz,
                              uint32_t *out_eff_osr);

/**
 * @brief Blocking read of up to `want_pairs` contiguous pairs from the ring buffer.
 *
 * Waits up to `timeout_ms` for `want_pairs` to accumulate. Returns number of pairs copied
 * (0 on timeout or stream error). A short read ends immediately before a gap.
 * @param ctx Active stream, single reader only.
 * @param dst Output storage for want_pairs pairs.
 * @param want_pairs Maximum frame length, in pairs.
 * @param timeout_ms Maximum wait in milliseconds.
 * @param out_dropped Optional count of missing pairs immediately before dst[0].
 * @param out_achieved_hz Optional delivery rate in pairs per second.
 * @return Number of contiguous pairs copied.
 */
uint32_t sigcap_stream_read(sigcap_stream_ctx_t *ctx,
                            sigcap_sample_pair_t *dst,
                            uint32_t want_pairs,
                            uint32_t timeout_ms,
                            uint32_t *out_dropped,
                            uint32_t *out_achieved_hz);

/**
 * @brief Diagnostic statistics from the most recent (or active) continuous stream.
 */
typedef struct {
    bool     valid;
    uint32_t eff_rate_hz;
    uint32_t eff_osr;
    uint32_t samples_produced;
    uint32_t drop_late;
    uint32_t drop_rvs;
    uint32_t drop_sram;
    uint32_t drop_psram;
    uint32_t max_isr_ns;
    uint32_t max_dt_ns;
    uint32_t sram_peak;
    uint32_t psram_peak;
} sigcap_stream_stats_t;

/**
 * @brief Stop Core-1 sampler cleanly, exit SPI back to bit-bang Mode 0, and free resources.
 */
void sigcap_stream_stop(sigcap_stream_ctx_t *ctx);

/**
 * @brief Retrieve diagnostic statistics from the last completed continuous stream.
 */
void sigcap_stream_get_last_stats(sigcap_stream_stats_t *out);

#ifdef __cplusplus
}
#endif
