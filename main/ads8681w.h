#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/spi_master.h"
#include "esp_err.h"
#include "ads8681w_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ADS8681W_TRANSPORT_BITBANG = 0,
    ADS8681W_TRANSPORT_SPI_1SDO,
    ADS8681W_TRANSPORT_SPI_2SDO_DIO,
} ads8681w_transport_t;

typedef struct {
    const char       *name;      /* e.g. "current" or "voltage" */
    const char       *refdes;    /* e.g. "U7" or "U8" */
    spi_host_device_t spi_host;  /* SPI2_HOST or SPI3_HOST */
    int               gpio_sclk;
    int               gpio_sdi;
    int               gpio_sdo0;
    int               gpio_sdo1;
    int               gpio_cs;
    int               gpio_rvs;
} ads8681w_config_t;

typedef struct {
    int rvs;
    int sdo0;
    int sdo1;
} ads8681w_pin_state_t;

typedef struct {
    uint16_t device_id_lo;
    uint16_t device_id_hi;
    uint16_t rst_pwrctl;
    uint16_t sdi_ctl;
    uint16_t sdo_ctl;
    uint16_t dataout_ctl;
    uint16_t range_sel;
    uint16_t alarm;
} ads8681w_regs_t;

typedef struct {
    ads8681w_config_t    cfg;
    ads8681w_transport_t transport;
    spi_device_handle_t  spi_dev;
    int                  spi_clock_hz;
    uint16_t             cached_range_reg;
    uint32_t             rvs_timeouts;
    uint32_t             bb_half_period_cycles;
    bool                 initialized;
} ads8681w_t;

/**
 * @brief Initialize GPIOs safely for one ADS8681W instance (bit-bang Mode 0).
 *
 * Sets CS high before enabling output, sets SCLK and SDI low, keeps SDO-0/SDO-1/RVS strictly inputs.
 */
esp_err_t ads8681w_init(ads8681w_t *dev, const ads8681w_config_t *cfg);

/**
 * @brief Read raw idle levels of RVS, SDO-0, SDO-1.
 */
ads8681w_pin_state_t ads8681w_read_pins(const ads8681w_t *dev);

/**
 * @brief Wait for RVS pin to reach target level with bounded timeout.
 *
 * @param elapsed_ns Optional measured wait duration in nanoseconds.
 */
esp_err_t ads8681w_wait_rvs(ads8681w_t *dev, int target_level, uint32_t timeout_us, uint32_t *elapsed_ns);

/**
 * @brief Execute a 32-clock Mode 0 bit-bang frame (single-SDO).
 *
 * Waits for RVS high before frame, pulls CS low, checks RVS dropped low, clocks 32 bits MSB-first,
 * raises CS high (starts conversion), and waits for RVS high.
 *
 * @param rvs_dropped_low Optional flag: true if RVS was observed low while CS was low.
 * @param conv_ns         Optional measured conversion time (CS rising -> RVS rising) in ns.
 */
esp_err_t ads8681w_bb_transfer32(ads8681w_t *dev, uint32_t tx_word, uint32_t *rx_word,
                                 bool *rvs_dropped_low, uint32_t *conv_ns);

/**
 * @brief Read a 16-bit conversion result via short 16-clock single-SDO bit-bang frame (SDI=0).
 */
esp_err_t ads8681w_bb_read16_single(ads8681w_t *dev, uint16_t *out_code, uint32_t *conv_ns);

/* Simultaneous REV A conversion, nonblocking if either ADC is busy. */
bool ads8681w_bb_pair(ads8681w_t *i, ads8681w_t *v, sigcap_sample_pair_t *pair);

/**
 * @brief Read a 16-bit result via short 8-clock dual-SDO bit-bang frame (SDI=0, SDO1_CONFIG=11b).
 */
esp_err_t ads8681w_bb_read16_dual(ads8681w_t *dev, uint16_t *out_code, uint32_t *conv_ns);

/**
 * @brief Write a 16-bit register via 32-bit bit-bang WRITE_HWORD frame.
 */
esp_err_t ads8681w_write_reg16(ads8681w_t *dev, uint16_t addr, uint16_t value);

/**
 * @brief Read a 16-bit register via 32-bit READ_HWORD followed by NOP frame.
 */
esp_err_t ads8681w_read_reg16(ads8681w_t *dev, uint16_t addr, uint16_t *out_value);

/**
 * @brief Read all key ADS8681W configuration and status registers.
 */
esp_err_t ads8681w_dump_regs(ads8681w_t *dev, ads8681w_regs_t *regs);

/**
 * @brief Print decoded register dump to stdout.
 */
void ads8681w_print_regs(const ads8681w_t *dev, const ads8681w_regs_t *regs);

/**
 * @brief Apply SigCap REV A bring-up defaults (Mode 0, single-SDO, no flags, +/-2.56 V int ref),
 *        verify every register via readback, and discard settling samples.
 */
esp_err_t ads8681w_configure_defaults(ads8681w_t *dev);

/**
 * @brief Clear latched ALARM_REG (0x20) tripped flags (TRP_VDD_L/H, TRP_IN_L/H, OVW).
 *
 * Reads ALARM_REG to clear clear-on-read latches, runs fresh settling conversions, and
 * verifies readback (pulsing VDD_AL_DIS via WKEY=0x69 if a sticky tripped latch persists
 * while no active alarm is present).
 */
esp_err_t ads8681w_clear_alarms(ads8681w_t *dev, uint16_t *before_out, uint16_t *after_out);

/**
 * @brief Set RANGE_SEL_REG (0x14) and verify via readback, discarding settling samples.
 */
esp_err_t ads8681w_set_range(ads8681w_t *dev, uint16_t range_reg_val);

/**
 * @brief Enter Single-SDO hardware SPI mode (MOSI=SDI, MISO=SDO-0, manual CS).
 */
esp_err_t ads8681w_enter_spi_1sdo(ads8681w_t *dev, int clock_hz);

/**
 * @brief Enter Dual-SDO half-duplex DIO hardware SPI mode (D=SDO-0 input-only, Q=SDO-1 input-only,
 *        SDI held low, manual CS). Configures SDO_CTL_REG = 0x0300 before switching.
 */
esp_err_t ads8681w_enter_spi_2sdo_dio(ads8681w_t *dev, int clock_hz);

/**
 * @brief Read one 16-bit sample in active hardware SPI mode (1-SDO or 2-SDO DIO).
 */
esp_err_t ads8681w_spi_read16(ads8681w_t *dev, uint16_t *out_code, uint32_t *conv_ns);

/**
 * @brief Safely leave hardware SPI mode, return pins to bit-bang GPIO control,
 *        and restore SDO_CTL_REG = 0x0000 (single-SDO).
 */
esp_err_t ads8681w_exit_spi(ads8681w_t *dev);

#ifdef __cplusplus
}
#endif
