#pragma once

/**
 * @file sigcap_board.h
 * @brief Hardware pinout and nominal conversion constants for SigCap REV A.
 *
 * Source of truth: SigCapHW docs/board-rev-a.json and docs/ESP32.md.
 * Module: ESP32-S3-MINI-1-N4R2 (4 MB Flash, 2 MB Quad PSRAM, 40 MHz XTAL).
 *
 * Pin safety invariants (NEVER violate):
 *   - GPIO19 / GPIO20: Native USB D- / D+ (preserve for USB Serial/JTAG).
 *   - GPIO26: Internal module PSRAM CS (do not use).
 *   - GPIO5, GPIO6, GPIO11, GPIO13: ADC SDO-0 / SDO-1 outputs (ESP inputs only;
 *     never transmit on D/Q in hardware SPI mode).
 *   - GPIO16, GPIO15: ADC RVS outputs (ESP inputs only).
 *   - No user LED and no ADC hardware reset GPIO exist on REV A.
 */

#include <stdint.h>

#define SIGCAP_BOARD_NAME           "SigCap"
#define SIGCAP_BOARD_REV            "REV_A"
#define SIGCAP_MODULE_NAME          "ESP32-S3-MINI-1-N4R2"
#define SIGCAP_FW_VERSION           "0.1.0-bringup"

#define SIGCAP_EXPECTED_FLASH_BYTES (4u * 1024u * 1024u)
#define SIGCAP_EXPECTED_PSRAM_BYTES (2u * 1024u * 1024u)

/* Fixed board GPIOs */
#define SIGCAP_GPIO_BOOT            0   /* SW2 pulls LOW; input only */
#define SIGCAP_GPIO_PWR_MUX_ST      1   /* TPS2116 ST: 0 = USB (VIN2), 1 = IRM (VIN1) */
#define SIGCAP_GPIO_USB_DM          19  /* Native USB D- (reserved) */
#define SIGCAP_GPIO_USB_DP          20  /* Native USB D+ (reserved) */
#define SIGCAP_GPIO_PSRAM_RESERVED  26  /* Internal N4R2 PSRAM (reserved) */
#define SIGCAP_GPIO_UART0_TX        43  /* J5 pin 1 (unused by default) */
#define SIGCAP_GPIO_UART0_RX        44  /* J5 pin 3 (unused by default) */

/* Current ADC (U7: ADS8681WRUMR) */
#define SIGCAP_I_ADC_REF            "U7"
#define SIGCAP_I_ADC_SCLK           4   /* Output */
#define SIGCAP_I_ADC_SDI            7   /* Output */
#define SIGCAP_I_ADC_SDO0           5   /* Input (Dual-RX D lane) */
#define SIGCAP_I_ADC_SDO1           6   /* Input (Dual-RX Q lane) */
#define SIGCAP_I_ADC_CS             17  /* Output (CONVST/CS, active low) */
#define SIGCAP_I_ADC_RVS            16  /* Input */

/* Voltage ADC (U8: ADS8681WRUMR) */
#define SIGCAP_V_ADC_REF            "U8"
#define SIGCAP_V_ADC_SCLK           12  /* Output */
#define SIGCAP_V_ADC_SDI            14  /* Output */
#define SIGCAP_V_ADC_SDO0           11  /* Input (Dual-RX D lane) */
#define SIGCAP_V_ADC_SDO1           13  /* Input (Dual-RX Q lane) */
#define SIGCAP_V_ADC_CS             10  /* Output (CONVST/CS, active low) */
#define SIGCAP_V_ADC_RVS            15  /* Input */

/* Nominal conversion constants (board-rev-a.json, +/-2.56 V range) */
#define SIGCAP_ADC_VREF_V           4.096
#define SIGCAP_ADC_RANGE_MIN_V      (-2.56)
#define SIGCAP_ADC_RANGE_MAX_V      (2.56)
#define SIGCAP_ADC_RANGE_SPAN_V     (5.12)
#define SIGCAP_ADC_ZERO_CODE        32768
#define SIGCAP_ADC_CODE_COUNT       65536.0

/* Current: 41 mV/A * (4900/4920) = 0.04083333333333333 V/A */
#define SIGCAP_I_NOMINAL_V_PER_A    (0.04083333333333333)
/* Voltage: 2 / 481 = 0.004158004158004158 V/V */
#define SIGCAP_V_NOMINAL_V_PER_V    (2.0 / 481.0)

/* Startup and timing defaults */
#define SIGCAP_ADC_STARTUP_MS       100
#define SIGCAP_ADC_RVS_TIMEOUT_US   1000
#define SIGCAP_ADC_SETTLE_SAMPLES   16
