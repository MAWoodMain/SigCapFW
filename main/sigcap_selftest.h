#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ads8681w.h"
#include "sigcap_cal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t total;
    uint32_t passed;
    uint32_t failed;
    uint32_t warned;
} sigcap_selftest_summary_t;

/**
 * @brief Run full automated hardware bring-up diagnostics from the ESP32-S3 perspective.
 *
 * Covers Stages 1-5 of FIRMWARE-HANDOFF.md:
 *   T1: Platform, Flash (4 MB), Quad PSRAM (2 MB + memtest), die temperature
 *   T2: Power mux status (GPIO1) and BOOT strap (GPIO0)
 *   T3: ADC idle pin state & RVS handshake timing (U7 & U8)
 *   T4: ADC register read/write, AVDD alarm check, scratch write/readback (U7 & U8)
 *   T5: ADC SDO-1 electrical connectivity via GPO mode (U7 & U8)
 *   T6: ADC Single-SDO test patterns (0x0000, 0xFFFF, alt-0/1, alt-00/11) & parity (U7 & U8)
 *   T7: ADC Dual-SDO bit-bang verification against Single-SDO (U7 & U8)
 *   T8: ADC Dual-SDO HW SPI DIO verification @ 1 MHz & 20 MHz + clean exit (U7 & U8)
 *   T9: Idle analog conversion & noise floor (1024 pairs @ 1 kSPS)
 *  T10: Throughput & skew characterization ladder (1 kSPS -> max dual-SDO LL)
 *  T11: NVS calibration persistence check
 */
sigcap_selftest_summary_t sigcap_selftest_run_all(ads8681w_t *adc_i, ads8681w_t *adc_v,
                                                  const sigcap_cal_t *cal);

/**
 * @brief Run single-SDO + dual-SDO test-pattern verification on one ADC.
 */
bool sigcap_selftest_adc_patterns(ads8681w_t *dev, bool verbose);

/**
 * @brief Run throughput & skew benchmark ladder across modes and sample rates.
 */
void sigcap_selftest_run_benchmark(ads8681w_t *adc_i, ads8681w_t *adc_v, const sigcap_cal_t *cal);

#ifdef __cplusplus
}
#endif
