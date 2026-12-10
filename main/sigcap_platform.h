#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t  chip_model;
    uint16_t chip_rev;
    uint8_t  cores;
    uint32_t cpu_freq_mhz;
    uint32_t flash_bytes;
    uint32_t flash_jedec_id;
    bool     psram_init;
    size_t   psram_bytes;
    size_t   free_internal_bytes;
    size_t   free_dma_bytes;
    size_t   free_psram_bytes;
    int      reset_reason;
    int      pwr_mux_st;        /* 0 = USB (VIN2), 1 = IRM (VIN1) */
    int      boot_gpio_level;   /* 1 = released, 0 = pressed */
    bool     temp_valid;
    float    temp_celsius;
    uint8_t  mac[6];
} sigcap_platform_info_t;

typedef struct {
    size_t   tested_bytes;
    bool     passed;
    uint32_t error_count;
    float    write_mb_s;
    float    read_mb_s;
} sigcap_psram_test_result_t;

/**
 * @brief Initialize board-level platform GPIOs (power mux status, BOOT input) and temp sensor.
 */
esp_err_t sigcap_platform_init(void);

/**
 * @brief Collect current platform, memory, power-mux, and thermal status.
 */
esp_err_t sigcap_platform_get_info(sigcap_platform_info_t *out);

/**
 * @brief Print formatted platform information to stdout (USB Serial/JTAG console).
 */
void sigcap_platform_print_info(const sigcap_platform_info_t *info);

/**
 * @brief Run pattern, walking-bit, and address-hash memory test on external PSRAM.
 */
esp_err_t sigcap_platform_test_psram(size_t test_bytes, sigcap_psram_test_result_t *res);

/**
 * @brief Human-readable reset reason string.
 */
const char *sigcap_reset_reason_str(int reason);

#ifdef __cplusplus
}
#endif
