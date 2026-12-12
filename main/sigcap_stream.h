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
 * @param rate_hz     Requested sample rate per channel (500..25000 Hz)
 * @param sclk_hz     SPI clock in Hz (10..26.7 MHz; default 20 MHz)
 * @param out_ctx     Receives allocated stream handle on ESP_OK
 * @param out_eff_hz  Optional: receives exact timer-quantized sample rate (Hz)
 */
esp_err_t sigcap_stream_start(ads8681w_t *adc_i,
                              ads8681w_t *adc_v,
                              uint32_t rate_hz,
                              uint32_t sclk_hz,
                              sigcap_stream_ctx_t **out_ctx,
                              uint32_t *out_eff_hz);

/**
 * @brief Blocking read of up to `want_pairs` contiguous pairs from the ring buffer.
 *
 * Waits up to `timeout_ms` for `want_pairs` to accumulate. Returns number of pairs copied
 * (0 on timeout or stream error).
 */
uint32_t sigcap_stream_read(sigcap_stream_ctx_t *ctx,
                            sigcap_sample_pair_t *dst,
                            uint32_t want_pairs,
                            uint32_t timeout_ms,
                            uint16_t *out_dropped,
                            uint32_t *out_achieved_hz);

/**
 * @brief Stop Core-1 sampler cleanly, exit SPI back to bit-bang Mode 0, and free resources.
 */
void sigcap_stream_stop(sigcap_stream_ctx_t *ctx);

#ifdef __cplusplus
}
#endif
