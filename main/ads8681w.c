#include "ads8681w.h"
#include "sigcap_board.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_sig_map.h"
#include "soc/gpio_struct.h"

static const char *TAG = "ads8681w";

static inline uint32_t cpu_mhz(void)
{
    return CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
}

static inline void delay_cycles(uint32_t cycles)
{
    uint32_t start = esp_cpu_get_cycle_count();
    while ((uint32_t)(esp_cpu_get_cycle_count() - start) < cycles) {
        /* busy wait for deterministic sub-microsecond SCLK timing */
    }
}

static inline void gpio_fast_set(int pin)
{
    if (pin < 32) {
        GPIO.out_w1ts = (1u << pin);
    } else {
        GPIO.out1_w1ts.val = (1u << (pin - 32));
    }
}

static inline void gpio_fast_clr(int pin)
{
    if (pin < 32) {
        GPIO.out_w1tc = (1u << pin);
    } else {
        GPIO.out1_w1tc.val = (1u << (pin - 32));
    }
}

static inline int gpio_fast_read(int pin)
{
    if (pin < 32) {
        return (int)((GPIO.in >> pin) & 1u);
    }
    return (int)((GPIO.in1.val >> (pin - 32)) & 1u);
}

static esp_err_t configure_bitbang_gpios(const ads8681w_config_t *cfg)
{
    /* 1. Inputs first: SDO-0, SDO-1, RVS — strictly input, no pull bias */
    gpio_reset_pin(cfg->gpio_sdo0);
    gpio_reset_pin(cfg->gpio_sdo1);
    gpio_reset_pin(cfg->gpio_rvs);
    gpio_config_t in_cfg = {
        .pin_bit_mask = (1ULL << cfg->gpio_sdo0) |
                        (1ULL << cfg->gpio_sdo1) |
                        (1ULL << cfg->gpio_rvs),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&in_cfg);
    if (err != ESP_OK) return err;

    /* 2. Latch CS HIGH, SCLK LOW, SDI LOW BEFORE enabling outputs (glitch-free) */
    gpio_reset_pin(cfg->gpio_cs);
    gpio_reset_pin(cfg->gpio_sclk);
    gpio_reset_pin(cfg->gpio_sdi);

    gpio_set_level(cfg->gpio_cs, 1);
    gpio_set_level(cfg->gpio_sclk, 0);
    gpio_set_level(cfg->gpio_sdi, 0);

    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << cfg->gpio_cs) |
                        (1ULL << cfg->gpio_sclk) |
                        (1ULL << cfg->gpio_sdi),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&out_cfg);
    if (err != ESP_OK) return err;

    /* Re-assert safe idle levels explicitly */
    gpio_set_level(cfg->gpio_cs, 1);
    gpio_set_level(cfg->gpio_sclk, 0);
    gpio_set_level(cfg->gpio_sdi, 0);
    return ESP_OK;
}

esp_err_t ads8681w_init(ads8681w_t *dev, const ads8681w_config_t *cfg)
{
    if (!dev || !cfg) return ESP_ERR_INVALID_ARG;
    memset(dev, 0, sizeof(*dev));
    dev->cfg = *cfg;
    dev->transport = ADS8681W_TRANSPORT_BITBANG;
    dev->cached_range_reg = ADS8681W_RANGE_BIP_3_00_VREF; /* POR default until configured */
    /* ~1 MHz SCLK -> 500 ns half period */
    dev->bb_half_period_cycles = (cpu_mhz() / 2u);
    if (dev->bb_half_period_cycles < 20u) {
        dev->bb_half_period_cycles = 20u;
    }

    esp_err_t err = configure_bitbang_gpios(cfg);
    if (err != ESP_OK) {
        return err;
    }
    dev->initialized = true;
    return ESP_OK;
}

ads8681w_pin_state_t ads8681w_read_pins(const ads8681w_t *dev)
{
    ads8681w_pin_state_t st = {0};
    if (!dev) return st;
    st.rvs  = gpio_fast_read(dev->cfg.gpio_rvs);
    st.sdo0 = gpio_fast_read(dev->cfg.gpio_sdo0);
    st.sdo1 = gpio_fast_read(dev->cfg.gpio_sdo1);
    return st;
}

esp_err_t ads8681w_wait_rvs(ads8681w_t *dev, int target_level, uint32_t timeout_us, uint32_t *elapsed_ns)
{
    if (!dev) return ESP_ERR_INVALID_ARG;
    const uint32_t mhz = cpu_mhz();
    const uint32_t timeout_cycles = timeout_us * mhz;
    const uint32_t start = esp_cpu_get_cycle_count();

    while (gpio_fast_read(dev->cfg.gpio_rvs) != target_level) {
        uint32_t dt = (uint32_t)(esp_cpu_get_cycle_count() - start);
        if (dt >= timeout_cycles) {
            dev->rvs_timeouts++;
            if (elapsed_ns) {
                *elapsed_ns = (uint32_t)(((uint64_t)dt * 1000u) / mhz);
            }
            return ESP_ERR_TIMEOUT;
        }
    }

    uint32_t dt = (uint32_t)(esp_cpu_get_cycle_count() - start);
    if (elapsed_ns) {
        *elapsed_ns = (uint32_t)(((uint64_t)dt * 1000u) / mhz);
    }
    return ESP_OK;
}

esp_err_t ads8681w_bb_transfer32(ads8681w_t *dev, uint32_t tx_word, uint32_t *rx_word,
                                 bool *rvs_dropped_low, uint32_t *conv_ns)
{
    if (!dev || !dev->initialized) return ESP_ERR_INVALID_STATE;
    if (dev->transport != ADS8681W_TRANSPORT_BITBANG) return ESP_ERR_INVALID_STATE;

    const int p_cs   = dev->cfg.gpio_cs;
    const int p_sclk = dev->cfg.gpio_sclk;
    const int p_sdi  = dev->cfg.gpio_sdi;
    const int p_sdo0 = dev->cfg.gpio_sdo0;
    const int p_rvs  = dev->cfg.gpio_rvs;
    const uint32_t half = dev->bb_half_period_cycles;

    /* Ensure previous conversion finished (RVS high) */
    esp_err_t err = ads8681w_wait_rvs(dev, 1, SIGCAP_ADC_RVS_TIMEOUT_US, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s (%s): RVS pre-frame timeout (RVS stuck low)", dev->cfg.name, dev->cfg.refdes);
        return err;
    }

    gpio_fast_clr(p_sclk);

    /* Pull CONVST/CS low -> ADC enables SDO-0 with MSB and drops RVS low */
    gpio_fast_clr(p_cs);
    delay_cycles(half);

    bool rvs_low = (gpio_fast_read(p_rvs) == 0);
    if (rvs_dropped_low) {
        *rvs_dropped_low = rvs_low;
    }

    uint32_t rx = 0;
    for (int bit = 31; bit >= 0; --bit) {
        if ((tx_word >> bit) & 1u) {
            gpio_fast_set(p_sdi);
        } else {
            gpio_fast_clr(p_sdi);
        }
        delay_cycles(half);

        /* SPI Mode 0: capture SDO-0 and latch SDI on SCLK rising edge */
        gpio_fast_set(p_sclk);
        rx = (rx << 1) | (uint32_t)gpio_fast_read(p_sdo0);
        delay_cycles(half);

        /* Falling edge launches next SDO-0 bit */
        gpio_fast_clr(p_sclk);
    }

    /* Hold SDI low after transfer, respect tHT_CKCS (>= 7.5 ns) */
    gpio_fast_clr(p_sdi);
    delay_cycles(half);

    /* Pull CONVST/CS high -> command executed, next conversion begins */
    gpio_fast_set(p_cs);

    if (rx_word) {
        *rx_word = rx;
    }

    /* Wait for conversion to finish (RVS rising, <= 665 ns nominal) */
    err = ads8681w_wait_rvs(dev, 1, SIGCAP_ADC_RVS_TIMEOUT_US, conv_ns);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s (%s): RVS post-frame conversion timeout", dev->cfg.name, dev->cfg.refdes);
        return err;
    }
    return ESP_OK;
}

esp_err_t ads8681w_bb_read16_single(ads8681w_t *dev, uint16_t *out_code, uint32_t *conv_ns)
{
    if (!dev || !dev->initialized || !out_code) return ESP_ERR_INVALID_ARG;
    if (dev->transport != ADS8681W_TRANSPORT_BITBANG) return ESP_ERR_INVALID_STATE;

    const int p_cs   = dev->cfg.gpio_cs;
    const int p_sclk = dev->cfg.gpio_sclk;
    const int p_sdi  = dev->cfg.gpio_sdi;
    const int p_sdo0 = dev->cfg.gpio_sdo0;
    const uint32_t half = dev->bb_half_period_cycles;

    esp_err_t err = ads8681w_wait_rvs(dev, 1, SIGCAP_ADC_RVS_TIMEOUT_US, NULL);
    if (err != ESP_OK) return err;

    gpio_fast_clr(p_sclk);
    gpio_fast_clr(p_sdi);
    gpio_fast_clr(p_cs);
    delay_cycles(half);

    uint16_t rx = 0;
    for (int i = 0; i < 16; ++i) {
        gpio_fast_set(p_sclk);
        rx = (uint16_t)((rx << 1) | (uint16_t)gpio_fast_read(p_sdo0));
        delay_cycles(half);
        gpio_fast_clr(p_sclk);
        delay_cycles(half);
    }

    gpio_fast_set(p_cs);
    *out_code = rx;

    return ads8681w_wait_rvs(dev, 1, SIGCAP_ADC_RVS_TIMEOUT_US, conv_ns);
}

esp_err_t ads8681w_bb_read16_dual(ads8681w_t *dev, uint16_t *out_code, uint32_t *conv_ns)
{
    if (!dev || !dev->initialized || !out_code) return ESP_ERR_INVALID_ARG;
    if (dev->transport != ADS8681W_TRANSPORT_BITBANG) return ESP_ERR_INVALID_STATE;

    const int p_cs   = dev->cfg.gpio_cs;
    const int p_sclk = dev->cfg.gpio_sclk;
    const int p_sdi  = dev->cfg.gpio_sdi;
    const int p_sdo0 = dev->cfg.gpio_sdo0;
    const int p_sdo1 = dev->cfg.gpio_sdo1;
    const uint32_t half = dev->bb_half_period_cycles;

    esp_err_t err = ads8681w_wait_rvs(dev, 1, SIGCAP_ADC_RVS_TIMEOUT_US, NULL);
    if (err != ESP_OK) return err;

    gpio_fast_clr(p_sclk);
    gpio_fast_clr(p_sdi);
    gpio_fast_clr(p_cs);
    delay_cycles(half);

    uint8_t b_sdo1 = 0;
    uint8_t b_sdo0 = 0;
    for (int i = 0; i < 8; ++i) {
        gpio_fast_set(p_sclk);
        b_sdo1 = (uint8_t)((b_sdo1 << 1) | (uint8_t)gpio_fast_read(p_sdo1));
        b_sdo0 = (uint8_t)((b_sdo0 << 1) | (uint8_t)gpio_fast_read(p_sdo0));
        delay_cycles(half);
        gpio_fast_clr(p_sclk);
        delay_cycles(half);
    }

    gpio_fast_set(p_cs);
    *out_code = ads8681w_interleave_dual_sdo16(b_sdo1, b_sdo0);

    return ads8681w_wait_rvs(dev, 1, SIGCAP_ADC_RVS_TIMEOUT_US, conv_ns);
}

esp_err_t ads8681w_write_reg16(ads8681w_t *dev, uint16_t addr, uint16_t value)
{
    if (!dev || !dev->initialized) return ESP_ERR_INVALID_STATE;
    if (dev->transport != ADS8681W_TRANSPORT_BITBANG) {
        esp_err_t err = ads8681w_exit_spi(dev);
        if (err != ESP_OK) return err;
    }
    uint32_t cmd = ads8681w_cmd_write_hword(addr, value);
    esp_err_t err = ads8681w_bb_transfer32(dev, cmd, NULL, NULL, NULL);
    if (err == ESP_OK && (addr & 0x1FEu) == ADS8681W_REG_RANGE_SEL) {
        dev->cached_range_reg = value;
    }
    return err;
}

esp_err_t ads8681w_read_reg16(ads8681w_t *dev, uint16_t addr, uint16_t *out_value)
{
    if (!dev || !dev->initialized || !out_value) return ESP_ERR_INVALID_ARG;
    if (dev->transport != ADS8681W_TRANSPORT_BITBANG) {
        esp_err_t err = ads8681w_exit_spi(dev);
        if (err != ESP_OK) return err;
    }

    /* Frame F: send READ_HWORD */
    esp_err_t err = ads8681w_bb_transfer32(dev, ads8681w_cmd_read_hword(addr), NULL, NULL, NULL);
    if (err != ESP_OK) return err;

    /* Frame F+1: send NOP and capture upper 16 bits of 32-bit response */
    uint32_t rx = 0;
    err = ads8681w_bb_transfer32(dev, ads8681w_cmd_nop(), &rx, NULL, NULL);
    if (err != ESP_OK) return err;

    *out_value = (uint16_t)(rx >> 16);
    return ESP_OK;
}

esp_err_t ads8681w_dump_regs(ads8681w_t *dev, ads8681w_regs_t *regs)
{
    if (!dev || !regs) return ESP_ERR_INVALID_ARG;
    memset(regs, 0, sizeof(*regs));

    esp_err_t err;
    if ((err = ads8681w_read_reg16(dev, ADS8681W_REG_DEVICE_ID,    &regs->device_id_lo)) != ESP_OK) return err;
    if ((err = ads8681w_read_reg16(dev, ADS8681W_REG_DEVICE_ID_HI, &regs->device_id_hi)) != ESP_OK) return err;
    if ((err = ads8681w_read_reg16(dev, ADS8681W_REG_RST_PWRCTL,   &regs->rst_pwrctl))   != ESP_OK) return err;
    if ((err = ads8681w_read_reg16(dev, ADS8681W_REG_SDI_CTL,      &regs->sdi_ctl))      != ESP_OK) return err;
    if ((err = ads8681w_read_reg16(dev, ADS8681W_REG_SDO_CTL,      &regs->sdo_ctl))      != ESP_OK) return err;
    if ((err = ads8681w_read_reg16(dev, ADS8681W_REG_DATAOUT_CTL,  &regs->dataout_ctl))  != ESP_OK) return err;
    if ((err = ads8681w_read_reg16(dev, ADS8681W_REG_RANGE_SEL,    &regs->range_sel))    != ESP_OK) return err;
    if ((err = ads8681w_read_reg16(dev, ADS8681W_REG_ALARM,        &regs->alarm))        != ESP_OK) return err;
    dev->cached_range_reg = regs->range_sel;
    return ESP_OK;
}

void ads8681w_print_regs(const ads8681w_t *dev, const ads8681w_regs_t *regs)
{
    if (!dev || !regs) return;
    printf("ADC %s (%s) registers:\n", dev->cfg.name, dev->cfg.refdes);
    printf("  DEVICE_ID  (0x00/0x02): lo=0x%04X hi=0x%04X (DEV_ADDR=%u)\n",
           regs->device_id_lo, regs->device_id_hi, (unsigned)(regs->device_id_hi & 0x0Fu));
    printf("  RST_PWRCTL (0x04)     : 0x%04X (WKEY=0x%02X VDD_AL_DIS=%u IN_AL_DIS=%u RSTn_APP=%u NAP=%u PD=%u)\n",
           regs->rst_pwrctl, (unsigned)(regs->rst_pwrctl >> 8),
           (unsigned)((regs->rst_pwrctl >> 5) & 1u),
           (unsigned)((regs->rst_pwrctl >> 4) & 1u),
           (unsigned)((regs->rst_pwrctl >> 2) & 1u),
           (unsigned)((regs->rst_pwrctl >> 1) & 1u),
           (unsigned)(regs->rst_pwrctl & 1u));
    printf("  SDI_CTL    (0x08)     : 0x%04X (SPI mode %u)\n",
           regs->sdi_ctl, (unsigned)(regs->sdi_ctl & 0x3u));
    printf("  SDO_CTL    (0x0C)     : 0x%04X (SDO1_CFG=%u GPO_VAL=%u SDO_MODE=%u)\n",
           regs->sdo_ctl,
           (unsigned)((regs->sdo_ctl >> 8) & 0x3u),
           (unsigned)((regs->sdo_ctl >> 12) & 1u),
           (unsigned)(regs->sdo_ctl & 0x3u));
    printf("  DATAOUT    (0x10)     : 0x%04X (DATA_VAL=%u PAR_EN=%u RANGE_INCL=%u DEV_ADDR_INCL=%u)\n",
           regs->dataout_ctl,
           (unsigned)(regs->dataout_ctl & 0x7u),
           (unsigned)((regs->dataout_ctl >> 3) & 1u),
           (unsigned)((regs->dataout_ctl >> 8) & 1u),
           (unsigned)((regs->dataout_ctl >> 14) & 1u));
    printf("  RANGE_SEL  (0x14)     : 0x%04X (%s, INTREF=%s)\n",
           regs->range_sel,
           ads8681w_range_name((uint8_t)(regs->range_sel & 0x0Fu)),
           (regs->range_sel & ADS8681W_RANGE_INTREF_DIS) ? "DISABLED" : "ENABLED");
    printf("  ALARM      (0x20)     : 0x%04X (ACT: VDD_L=%u VDD_H=%u IN_L=%u IN_H=%u | TRP: VDD_L=%u VDD_H=%u IN_L=%u IN_H=%u | OVW=%u)\n",
           regs->alarm,
           (unsigned)((regs->alarm >> 15) & 1u),
           (unsigned)((regs->alarm >> 14) & 1u),
           (unsigned)((regs->alarm >> 11) & 1u),
           (unsigned)((regs->alarm >> 10) & 1u),
           (unsigned)((regs->alarm >> 7) & 1u),
           (unsigned)((regs->alarm >> 6) & 1u),
           (unsigned)((regs->alarm >> 5) & 1u),
           (unsigned)((regs->alarm >> 4) & 1u),
           (unsigned)(regs->alarm & 1u));
}

static esp_err_t write_and_verify(ads8681w_t *dev, uint16_t addr, uint16_t val, uint16_t mask)
{
    esp_err_t err = ads8681w_write_reg16(dev, addr, val);
    if (err != ESP_OK) return err;

    uint16_t rb = 0;
    err = ads8681w_read_reg16(dev, addr, &rb);
    if (err != ESP_OK) return err;

    if ((rb & mask) != (val & mask)) {
        ESP_LOGE(TAG, "%s (%s): reg 0x%02X verify mismatch: wrote 0x%04X, read 0x%04X",
                 dev->cfg.name, dev->cfg.refdes, addr, val, rb);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t ads8681w_configure_defaults(ads8681w_t *dev)
{
    if (!dev || !dev->initialized) return ESP_ERR_INVALID_STATE;
    if (dev->transport != ADS8681W_TRANSPORT_BITBANG) {
        esp_err_t err = ads8681w_exit_spi(dev);
        if (err != ESP_OK) return err;
    }

    /*
     * First explicitly clear DATAOUT_CTL_REG and SDO_CTL_REG in case a prior run
     * left the ADC in dual-SDO or fixed test-pattern mode (no ADC HW reset pin).
     * SDI writes are always 32-bit Mode 0 frames.
     */
    esp_err_t err;
    if ((err = ads8681w_write_reg16(dev, ADS8681W_REG_SDI_CTL,     ADS8681W_SDI_MODE_0))          != ESP_OK) return err;
    if ((err = ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL,     ADS8681W_SDO_MODE_SPI))        != ESP_OK) return err;
    if ((err = ads8681w_write_reg16(dev, ADS8681W_REG_DATAOUT_CTL, ADS8681W_DATA_VAL_CONV))       != ESP_OK) return err;

    /* Now verify all four bring-up registers via readback */
    if ((err = write_and_verify(dev, ADS8681W_REG_SDI_CTL,     ADS8681W_SDI_MODE_0,            0x0003u)) != ESP_OK) return err;
    if ((err = write_and_verify(dev, ADS8681W_REG_SDO_CTL,     ADS8681W_SDO_MODE_SPI,          0x1343u)) != ESP_OK) return err;
    if ((err = write_and_verify(dev, ADS8681W_REG_DATAOUT_CTL, ADS8681W_DATA_VAL_CONV,         0x7D0Fu)) != ESP_OK) return err;
    if ((err = write_and_verify(dev, ADS8681W_REG_RANGE_SEL,   ADS8681W_RANGE_BIP_0_625_VREF,  0x004Fu)) != ESP_OK) return err;

    /* Discard settling / pending register-readback frames */
    for (int i = 0; i < SIGCAP_ADC_SETTLE_SAMPLES; ++i) {
        uint16_t dummy = 0;
        err = ads8681w_bb_read16_single(dev, &dummy, NULL);
        if (err != ESP_OK) return err;
    }

    /* Clear any power-on / transient tripped alarm latches after defaults are applied */
    (void)ads8681w_clear_alarms(dev, NULL, NULL);
    return ESP_OK;
}

esp_err_t ads8681w_clear_alarms(ads8681w_t *dev, uint16_t *before_out, uint16_t *after_out)
{
    if (!dev || !dev->initialized) return ESP_ERR_INVALID_STATE;
    if (dev->transport != ADS8681W_TRANSPORT_BITBANG) {
        esp_err_t err = ads8681w_exit_spi(dev);
        if (err != ESP_OK) return err;
    }

    /* 1st read of ALARM_REG (0x20) returns prior state and clears clear-on-read tripped flags */
    uint16_t before = 0;
    esp_err_t err = ads8681w_read_reg16(dev, ADS8681W_REG_ALARM, &before);
    if (err != ESP_OK) return err;

    /* Run two fresh conversions so the ADC re-evaluates live AVDD/AIN */
    for (int i = 0; i < 2; ++i) {
        uint16_t dummy = 0;
        err = ads8681w_bb_read16_single(dev, &dummy, NULL);
        if (err != ESP_OK) return err;
    }

    /* 2nd read verifies whether the tripped latch is now clear */
    uint16_t after = 0;
    err = ads8681w_read_reg16(dev, ADS8681W_REG_ALARM, &after);
    if (err != ESP_OK) return err;

    /*
     * If a sticky TRP_VDD_* flag remained set while ACTIVE_VDD_* is 0, pulse
     * VDD_AL_DIS (1 -> 0) via WKEY=0x69 in RST_PWRCTL_REG (0x04) to reset the
     * internal VDD alarm latch, then re-read.
     */
    const uint16_t active_mask = ADS8681W_ALARM_ACTIVE_VDD_L | ADS8681W_ALARM_ACTIVE_VDD_H |
                                 ADS8681W_ALARM_ACTIVE_IN_L  | ADS8681W_ALARM_ACTIVE_IN_H;
    const uint16_t tripped_mask = ADS8681W_ALARM_TRP_VDD_L | ADS8681W_ALARM_TRP_VDD_H |
                                  ADS8681W_ALARM_TRP_IN_L  | ADS8681W_ALARM_TRP_IN_H |
                                  ADS8681W_ALARM_OVW;
    if ((after & tripped_mask) != 0u && (after & active_mask) == 0u) {
        (void)ads8681w_write_reg16(dev, ADS8681W_REG_RST_PWRCTL,
            ADS8681W_RST_PWRCTL_WKEY_VAL | ADS8681W_RST_PWRCTL_VDD_AL_DIS | ADS8681W_RST_PWRCTL_IN_AL_DIS);
        uint16_t dummy = 0;
        (void)ads8681w_bb_read16_single(dev, &dummy, NULL);
        (void)ads8681w_write_reg16(dev, ADS8681W_REG_RST_PWRCTL, ADS8681W_RST_PWRCTL_WKEY_VAL);
        for (int i = 0; i < 2; ++i) {
            (void)ads8681w_bb_read16_single(dev, &dummy, NULL);
        }
        /* One clear-on-read + one verification read */
        (void)ads8681w_read_reg16(dev, ADS8681W_REG_ALARM, &dummy);
        err = ads8681w_read_reg16(dev, ADS8681W_REG_ALARM, &after);
        if (err != ESP_OK) return err;
    }

    if (before_out) *before_out = before;
    if (after_out)  *after_out  = after;
    return ESP_OK;
}

esp_err_t ads8681w_set_range(ads8681w_t *dev, uint16_t range_reg_val)
{
    if (!dev || !dev->initialized) return ESP_ERR_INVALID_STATE;
    esp_err_t err = write_and_verify(dev, ADS8681W_REG_RANGE_SEL, range_reg_val, 0x004Fu);
    if (err != ESP_OK) return err;

    /* Discard settling conversions after range switch */
    for (int i = 0; i < SIGCAP_ADC_SETTLE_SAMPLES; ++i) {
        uint16_t dummy = 0;
        err = ads8681w_bb_read16_single(dev, &dummy, NULL);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

esp_err_t ads8681w_enter_spi_1sdo(ads8681w_t *dev, int clock_hz)
{
    if (!dev || !dev->initialized) return ESP_ERR_INVALID_STATE;
    if (dev->transport != ADS8681W_TRANSPORT_BITBANG) {
        esp_err_t err = ads8681w_exit_spi(dev);
        if (err != ESP_OK) return err;
    }

    /* Ensure single-SDO mode on ADC */
    esp_err_t err = write_and_verify(dev, ADS8681W_REG_SDO_CTL, ADS8681W_SDO_MODE_SPI, 0x1343u);
    if (err != ESP_OK) return err;

    /* Keep CS HIGH while switching pin mux to SPI peripheral */
    gpio_fast_set(dev->cfg.gpio_cs);

    spi_bus_config_t buscfg = {
        .mosi_io_num = dev->cfg.gpio_sdi,
        .miso_io_num = dev->cfg.gpio_sdo0,
        .sclk_io_num = dev->cfg.gpio_sclk,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 32,
        .flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_GPIO_PINS,
    };
    err = spi_bus_initialize(dev->cfg.spi_host, &buscfg, SPI_DMA_DISABLED);
    if (err != ESP_OK) {
        configure_bitbang_gpios(&dev->cfg);
        return err;
    }

    spi_device_interface_config_t devcfg = {
        .command_bits = 0,
        .address_bits = 0,
        .dummy_bits = 0,
        .mode = 0,
        .clock_speed_hz = clock_hz,
        .spics_io_num = -1, /* Manual CS for simultaneous dual-ADC triggering */
        .queue_size = 1,
        .flags = 0,
    };
    err = spi_bus_add_device(dev->cfg.spi_host, &devcfg, &dev->spi_dev);
    if (err != ESP_OK) {
        spi_bus_free(dev->cfg.spi_host);
        configure_bitbang_gpios(&dev->cfg);
        return err;
    }

    dev->spi_clock_hz = clock_hz;
    dev->transport = ADS8681W_TRANSPORT_SPI_1SDO;
    return ESP_OK;
}

esp_err_t ads8681w_enter_spi_2sdo_dio(ads8681w_t *dev, int clock_hz)
{
    if (!dev || !dev->initialized) return ESP_ERR_INVALID_STATE;
    if (dev->transport != ADS8681W_TRANSPORT_BITBANG) {
        esp_err_t err = ads8681w_exit_spi(dev);
        if (err != ESP_OK) return err;
    }

    /*
     * Switch ADC to Dual-SDO (SDO1_CONFIG = 11b -> 0x0300).
     * Do NOT verify via single-SDO read_reg16 after writing 0x0300 because SDO-1 is now active!
     * Instead verify via Dual-SDO test patterns or readback after restoring single-SDO.
     */
    esp_err_t err = ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL,
                                         ADS8681W_SDO1_CFG_DUAL_SDO | ADS8681W_SDO_MODE_SPI);
    if (err != ESP_OK) return err;

    /* Hold CS HIGH (ADC SDO-0/SDO-1 are Hi-Z while CS=HIGH) and hold separate SDI LOW */
    gpio_fast_set(dev->cfg.gpio_cs);
    gpio_fast_clr(dev->cfg.gpio_sdi);

    spi_bus_config_t buscfg = {
        .mosi_io_num = dev->cfg.gpio_sdo0, /* D lane <- SDO-0 (bits 14,12..0) */
        .miso_io_num = dev->cfg.gpio_sdo1, /* Q lane <- SDO-1 (bits 15,13..1) */
        .sclk_io_num = dev->cfg.gpio_sclk,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 32,
        .flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_DUAL | SPICOMMON_BUSFLAG_GPIO_PINS,
    };
    err = spi_bus_initialize(dev->cfg.spi_host, &buscfg, SPI_DMA_DISABLED);
    if (err != ESP_OK) {
        configure_bitbang_gpios(&dev->cfg);
        ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL, ADS8681W_SDO_MODE_SPI);
        return err;
    }

    /*
     * HARDWARE SAFETY GUARD (zero bus contention):
     * spi_bus_initialize() connects spid_out/spiq_out with INPUT_OUTPUT for bidirectional DIO.
     * Because SDO-0 and SDO-1 are strictly ADC OUTPUTS and we only execute receive-only DIO
     * transfers, immediately detach the ESP output signals and force both pins to pure INPUT
     * while keeping spid_in and spiq_in routed to the SPI peripheral!
     */
    esp_rom_gpio_connect_out_signal(dev->cfg.gpio_sdo0, SIG_GPIO_OUT_IDX, false, false);
    esp_rom_gpio_connect_out_signal(dev->cfg.gpio_sdo1, SIG_GPIO_OUT_IDX, false, false);
    gpio_set_direction(dev->cfg.gpio_sdo0, GPIO_MODE_INPUT);
    gpio_set_direction(dev->cfg.gpio_sdo1, GPIO_MODE_INPUT);

    spi_device_interface_config_t devcfg = {
        .command_bits = 0,
        .address_bits = 0,
        .dummy_bits = 0,
        .mode = 0,
        .clock_speed_hz = clock_hz,
        .spics_io_num = -1, /* Manual CS */
        .queue_size = 1,
        .flags = SPI_DEVICE_HALFDUPLEX,
    };
    err = spi_bus_add_device(dev->cfg.spi_host, &devcfg, &dev->spi_dev);
    if (err != ESP_OK) {
        spi_bus_free(dev->cfg.spi_host);
        configure_bitbang_gpios(&dev->cfg);
        ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL, ADS8681W_SDO_MODE_SPI);
        return err;
    }

    dev->spi_clock_hz = clock_hz;
    dev->transport = ADS8681W_TRANSPORT_SPI_2SDO_DIO;
    return ESP_OK;
}

esp_err_t ads8681w_spi_read16(ads8681w_t *dev, uint16_t *out_code, uint32_t *conv_ns)
{
    if (!dev || !dev->initialized || !out_code) return ESP_ERR_INVALID_ARG;
    if (dev->transport == ADS8681W_TRANSPORT_BITBANG || !dev->spi_dev) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = ads8681w_wait_rvs(dev, 1, SIGCAP_ADC_RVS_TIMEOUT_US, NULL);
    if (err != ESP_OK) return err;

    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    if (dev->transport == ADS8681W_TRANSPORT_SPI_2SDO_DIO) {
        t.flags = SPI_TRANS_MODE_DIO | SPI_TRANS_USE_RXDATA;
        t.length = 0;
        t.rxlength = 16;
    } else {
        t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        t.length = 16;
        t.rxlength = 16;
        t.tx_data[0] = 0x00;
        t.tx_data[1] = 0x00;
    }

    gpio_fast_clr(dev->cfg.gpio_cs);
    err = spi_device_polling_transmit(dev->spi_dev, &t);
    /* Ensure minimum acquisition time (335 ns) before raising CS */
    delay_cycles((cpu_mhz() * 400u) / 1000u);
    gpio_fast_set(dev->cfg.gpio_cs);

    if (err != ESP_OK) return err;

    *out_code = ads8681w_decode_esp_dio16(t.rx_data);
    return ads8681w_wait_rvs(dev, 1, SIGCAP_ADC_RVS_TIMEOUT_US, conv_ns);
}

esp_err_t ads8681w_exit_spi(ads8681w_t *dev)
{
    if (!dev || !dev->initialized) return ESP_ERR_INVALID_STATE;
    if (dev->transport == ADS8681W_TRANSPORT_BITBANG) {
        return ESP_OK;
    }

    const bool was_dual = (dev->transport == ADS8681W_TRANSPORT_SPI_2SDO_DIO);
    gpio_fast_set(dev->cfg.gpio_cs);

    if (dev->spi_dev) {
        spi_bus_remove_device(dev->spi_dev);
        dev->spi_dev = NULL;
    }
    spi_bus_free(dev->cfg.spi_host);

    esp_err_t err = configure_bitbang_gpios(&dev->cfg);
    dev->transport = ADS8681W_TRANSPORT_BITBANG;
    dev->spi_clock_hz = 0;
    if (err != ESP_OK) return err;

    if (was_dual) {
        /* Restore single-SDO mode on ADC so subsequent register readbacks work cleanly */
        err = write_and_verify(dev, ADS8681W_REG_SDO_CTL, ADS8681W_SDO_MODE_SPI, 0x1343u);
    }
    return err;
}

bool ads8681w_bb_pair(ads8681w_t *i, ads8681w_t *v, sigcap_sample_pair_t *pair)
{
    // Both buses are in GPIO bank 0 on REV A. A single CS edge launches
    // both conversions. The current frame returns the previous conversion.
    if (i->transport != ADS8681W_TRANSPORT_BITBANG || v->transport != ADS8681W_TRANSPORT_BITBANG)
        return false;
    uint32_t ready = (1u << i->cfg.gpio_rvs) | (1u << v->cfg.gpio_rvs);
    if ((GPIO.in & ready) != ready) return false;
    uint32_t cs = (1u << i->cfg.gpio_cs) | (1u << v->cfg.gpio_cs);
    uint32_t clk = (1u << i->cfg.gpio_sclk) | (1u << v->cfg.gpio_sclk);
    uint32_t half = i->bb_half_period_cycles;
    GPIO.out_w1tc = clk | (1u << i->cfg.gpio_sdi) | (1u << v->cfg.gpio_sdi);
    GPIO.out_w1tc = cs;
    delay_cycles(half);
    uint16_t ci = 0, cv = 0;
    for (int bit = 0; bit < 16; ++bit) {
        GPIO.out_w1ts = clk;
        uint32_t pins = GPIO.in;
        ci = (ci << 1) | ((pins >> i->cfg.gpio_sdo0) & 1u);
        cv = (cv << 1) | ((pins >> v->cfg.gpio_sdo0) & 1u);
        delay_cycles(half);
        GPIO.out_w1tc = clk;
        delay_cycles(half);
    }
    GPIO.out_w1ts = cs;
    *pair = (sigcap_sample_pair_t){ci, cv};
    return true;
}
