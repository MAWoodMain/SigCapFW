#include "sigcap_capture.h"
#include "sigcap_board.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "driver/spi_master.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/spi_ll.h"
#include "mbedtls/base64.h"
#include "soc/gpio_struct.h"
#include "soc/spi_struct.h"

static const char *TAG = "capture";

static sigcap_sample_pair_t *s_buf = NULL;
static size_t s_max_pairs = 0;
static uint32_t s_last_count = 0;
static bool s_in_psram = false;
static uint32_t s_req_osr = 0; /* 0 = auto, 1 = raw, 2..64 = explicit */

void sigcap_capture_set_osr(uint32_t osr)
{
    s_req_osr = (osr > 64u) ? 64u : osr;
}

static inline uint32_t cpu_mhz(void)
{
    return CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
}

static inline spi_dev_t *host_to_hw(spi_host_device_t host)
{
    return (host == SPI2_HOST) ? &GPSPI2 : &GPSPI3;
}

const char *sigcap_capture_mode_name(sigcap_capture_mode_t mode)
{
    switch (mode) {
        case SIGCAP_CAP_MODE_BITBANG_1SDO: return "bitbang-1sdo";
        case SIGCAP_CAP_MODE_SPI_1SDO:     return "spi-1sdo";
        case SIGCAP_CAP_MODE_SPI_2SDO_DIO: return "spi-2sdo-dio";
        case SIGCAP_CAP_MODE_SPI_2SDO_LL:  return "spi-2sdo-ll";
        default:                           return "unknown";
    }
}

esp_err_t sigcap_capture_init(size_t max_pairs)
{
    if (s_buf != NULL) {
        return ESP_OK;
    }
    size_t bytes = max_pairs * sizeof(sigcap_sample_pair_t);
    s_buf = (sigcap_sample_pair_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_buf != NULL) {
        s_in_psram = true;
        s_max_pairs = max_pairs;
        ESP_LOGI(TAG, "Capture buffer: %u pairs (%u KiB) in PSRAM",
                 (unsigned)s_max_pairs, (unsigned)(bytes / 1024u));
        return ESP_OK;
    }

    /* Fallback to smaller internal RAM buffer if PSRAM unavailable */
    size_t fallback_pairs = 8192;
    if (fallback_pairs > max_pairs) fallback_pairs = max_pairs;
    s_buf = (sigcap_sample_pair_t *)heap_caps_malloc(fallback_pairs * sizeof(sigcap_sample_pair_t),
                                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_buf) {
        return ESP_ERR_NO_MEM;
    }
    s_in_psram = false;
    s_max_pairs = fallback_pairs;
    ESP_LOGW(TAG, "PSRAM alloc failed; fallback capture buffer: %u pairs in internal RAM",
             (unsigned)s_max_pairs);
    return ESP_OK;
}

size_t sigcap_capture_max_pairs(void)
{
    return s_max_pairs;
}

const sigcap_sample_pair_t *sigcap_capture_get_buffer(uint32_t *out_count)
{
    if (out_count) *out_count = s_last_count;
    return s_buf;
}

sigcap_sample_pair_t *sigcap_capture_get_raw_buf(size_t *out_cap_pairs)
{
    if (out_cap_pairs) *out_cap_pairs = s_max_pairs;
    return s_buf;
}

static void compute_stats(const sigcap_sample_pair_t *pairs, uint32_t count, bool is_current,
                          uint16_t range_reg, const sigcap_cal_t *cal, sigcap_chan_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    if (count == 0) return;

    uint16_t mn = 0xFFFFu;
    uint16_t mx = 0x0000u;
    double sum = 0.0;
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t c = is_current ? pairs[i].current_code : pairs[i].voltage_code;
        if (c < mn) mn = c;
        if (c > mx) mx = c;
        sum += (double)c;
    }
    double mean = sum / (double)count;

    double var_sum = 0.0;
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t c = is_current ? pairs[i].current_code : pairs[i].voltage_code;
        double d = (double)c - mean;
        var_sum += d * d;
    }
    double std_c = sqrt(var_sum / (double)count);

    double span_v = ads8681w_range_span_volts((uint8_t)(range_reg & 0x0Fu), SIGCAP_ADC_VREF_V);
    double lsb_v = span_v / 65536.0;
    double zero_c = is_current ? cal->i_zero_code : cal->v_zero_code;
    double scale  = is_current ? cal->i_v_per_a   : cal->v_v_per_v;
    double pol    = is_current ? cal->i_polarity  : cal->v_polarity;

    st->min_code     = mn;
    st->max_code     = mx;
    st->mean_code    = mean;
    st->std_code     = std_c;
    st->mean_adc_mv  = ((mean - 32768.0) * lsb_v) * 1000.0;
    st->rms_noise_uv = (std_c * lsb_v) * 1e6;
    st->mean_eng     = pol * (((mean - zero_c) * lsb_v) / scale);
    st->ac_rms_eng   = (std_c * lsb_v) / scale;
    st->pk_pk_eng    = ((double)(mx - mn) * lsb_v) / scale;
}

static inline bool wait_both_rvs_high(uint32_t rvs_mask, uint32_t timeout_cycles)
{
    uint32_t t0 = esp_cpu_get_cycle_count();
    while ((GPIO.in & rvs_mask) != rvs_mask) {
        if ((uint32_t)(esp_cpu_get_cycle_count() - t0) >= timeout_cycles) {
            return false;
        }
    }
    return true;
}

esp_err_t sigcap_capture_run(ads8681w_t *adc_i, ads8681w_t *adc_v,
                             const sigcap_cal_t *cal,
                             sigcap_capture_mode_t mode,
                             uint32_t count,
                             uint32_t rate_hz,
                             uint32_t sclk_hz,
                             sigcap_capture_result_t *res)
{
    if (!adc_i || !adc_v || !cal || !res || !s_buf) return ESP_ERR_INVALID_ARG;
    if (count == 0 || count > s_max_pairs) return ESP_ERR_INVALID_SIZE;

    memset(res, 0, sizeof(*res));
    res->mode = mode;
    res->sample_count = count;
    res->requested_rate_hz = rate_hz;
    res->i_range_reg = adc_i->cached_range_reg;
    res->v_range_reg = adc_v->cached_range_reg;
    res->buffer_in_psram = s_in_psram;

    if (sclk_hz == 0) {
        sclk_hz = (mode == SIGCAP_CAP_MODE_BITBANG_1SDO) ? 1000000u : 20000000u;
    }
    res->sclk_hz = sclk_hz;

    esp_err_t err = ESP_OK;

    /* Prepare transport mode on both ADCs */
    if (mode == SIGCAP_CAP_MODE_BITBANG_1SDO) {
        if ((err = ads8681w_exit_spi(adc_i)) != ESP_OK) return err;
        if ((err = ads8681w_exit_spi(adc_v)) != ESP_OK) return err;
    } else if (mode == SIGCAP_CAP_MODE_SPI_1SDO) {
        if ((err = ads8681w_enter_spi_1sdo(adc_i, (int)sclk_hz)) != ESP_OK) return err;
        if ((err = ads8681w_enter_spi_1sdo(adc_v, (int)sclk_hz)) != ESP_OK) {
            ads8681w_exit_spi(adc_i);
            return err;
        }
    } else {
        if ((err = ads8681w_enter_spi_2sdo_dio(adc_i, (int)sclk_hz)) != ESP_OK) return err;
        if ((err = ads8681w_enter_spi_2sdo_dio(adc_v, (int)sclk_hz)) != ESP_OK) {
            ads8681w_exit_spi(adc_i);
            return err;
        }
    }

    const uint32_t mhz = cpu_mhz();
    const uint32_t period_cycles = (rate_hz > 0) ? ((mhz * 1000000u) / rate_hz) : 0u;
    const uint32_t acq_min_cycles = (mhz * 400u) / 1000u; /* >= 335 ns spec + margin */
    const uint32_t rvs_timeout_cycles = SIGCAP_ADC_RVS_TIMEOUT_US * mhz;

    /* Both CS pins (17, 10) and both RVS pins (16, 15) are in GPIO bank 0 (<32) */
    const uint32_t cs_mask  = (1u << adc_i->cfg.gpio_cs) | (1u << adc_v->cfg.gpio_cs);
    const uint32_t rvs_mask = (1u << adc_i->cfg.gpio_rvs) | (1u << adc_v->cfg.gpio_rvs);

    uint32_t min_dt_cyc = 0xFFFFFFFFu;
    uint32_t max_dt_cyc = 0;
    uint32_t dropped = 0;
    uint32_t timeouts = 0;
    int32_t  skew_ns = 0;

    int64_t t_start_us = 0;
    int64_t t_end_us = 0;

    if (mode == SIGCAP_CAP_MODE_BITBANG_1SDO) {
        /* Discard 2 settling conversions first */
        uint16_t dummy = 0;
        ads8681w_bb_read16_single(adc_i, &dummy, NULL);
        ads8681w_bb_read16_single(adc_v, &dummy, NULL);

        t_start_us = esp_timer_get_time();
        uint32_t next_cyc = esp_cpu_get_cycle_count();
        uint32_t prev_cyc = next_cyc;

        for (uint32_t i = 0; i < count; ++i) {
            if (period_cycles > 0 && i > 0) {
                next_cyc += period_cycles;
                int32_t rem = (int32_t)(next_cyc - esp_cpu_get_cycle_count());
                if (rem < 0) {
                    dropped++;
                    next_cyc = esp_cpu_get_cycle_count();
                } else {
                    /* Yield to IDLE task for long periods (> 2 ms) so WDT stays happy */
                    if ((uint32_t)rem > (mhz * 2000u)) {
                        vTaskDelay(1);
                    }
                    while ((int32_t)(next_cyc - esp_cpu_get_cycle_count()) > 0) {}
                }
            }

            uint32_t c0 = esp_cpu_get_cycle_count();
            uint16_t ci = 0, cv = 0;
            if (ads8681w_bb_read16_single(adc_i, &ci, NULL) != ESP_OK) timeouts++;
            uint32_t c1 = esp_cpu_get_cycle_count();
            if (ads8681w_bb_read16_single(adc_v, &cv, NULL) != ESP_OK) timeouts++;

            if (i == 0) {
                skew_ns = (int32_t)(((uint64_t)(c1 - c0) * 1000u) / mhz);
            }
            if (i > 0) {
                uint32_t dt = (uint32_t)(c0 - prev_cyc);
                if (dt < min_dt_cyc) min_dt_cyc = dt;
                if (dt > max_dt_cyc) max_dt_cyc = dt;
            }
            prev_cyc = c0;

            s_buf[i].current_code = ci;
            s_buf[i].voltage_code = cv;

            if ((i & 0x3FFu) == 0 && period_cycles > (mhz * 500u)) {
                taskYIELD();
            }
        }
        t_end_us = esp_timer_get_time();
    } else {
        /* Hardware SPI modes: SPI_1SDO, SPI_2SDO_DIO, SPI_2SDO_LL */
        spi_device_acquire_bus(adc_i->spi_dev, portMAX_DELAY);
        spi_device_acquire_bus(adc_v->spi_dev, portMAX_DELAY);

        spi_transaction_t ti, tv;
        memset(&ti, 0, sizeof(ti));
        memset(&tv, 0, sizeof(tv));

        if (mode == SIGCAP_CAP_MODE_SPI_1SDO) {
            ti.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
            ti.length = 16;
            ti.rxlength = 16;
            tv = ti;
        } else {
            ti.flags = SPI_TRANS_MODE_DIO | SPI_TRANS_USE_RXDATA;
            ti.length = 0;
            ti.rxlength = 16;
            tv = ti;
        }

        /* Prime both SPI peripherals + discard 2 settling conversions */
        for (int p = 0; p < 2; ++p) {
            wait_both_rvs_high(rvs_mask, rvs_timeout_cycles);
            GPIO.out_w1tc = cs_mask;
            spi_device_polling_start(adc_i->spi_dev, &ti, portMAX_DELAY);
            spi_device_polling_start(adc_v->spi_dev, &tv, portMAX_DELAY);
            spi_device_polling_end(adc_i->spi_dev, portMAX_DELAY);
            spi_device_polling_end(adc_v->spi_dev, portMAX_DELAY);
            uint32_t t_acq = esp_cpu_get_cycle_count();
            while ((uint32_t)(esp_cpu_get_cycle_count() - t_acq) < acq_min_cycles) {}
            GPIO.out_w1ts = cs_mask;
        }

        /* Simultaneous CS assertion via single GPIO.out_w1ts -> ~0 ns skew (< 5 ns PCB/pin skew) */
        skew_ns = 0;

        const bool use_ll = (mode == SIGCAP_CAP_MODE_SPI_2SDO_LL);
        spi_dev_t *hw_i = host_to_hw(adc_i->cfg.spi_host);
        spi_dev_t *hw_v = host_to_hw(adc_v->cfg.spi_host);

        /* Compute safe OSR for LL-2SDO finite bursts when rate_hz > 0 (matching stream margin) */
        uint32_t eff_osr = 1u;
        uint32_t sub_cyc = 0u;
        if (use_ll && period_cycles > 0) {
            const uint32_t mhz = cpu_mhz();
            uint32_t period_us_x10 = (uint32_t)(((uint64_t)period_cycles * 10ull) / mhz);
            uint32_t margin_us_x10 = period_us_x10 / 7u;
            if (margin_us_x10 < 75u)  margin_us_x10 = 75u;
            if (margin_us_x10 > 250u) margin_us_x10 = 250u;
            uint32_t max_osr = (period_us_x10 > margin_us_x10 + 25u)
                                   ? ((period_us_x10 - margin_us_x10) / 25u)
                                   : 1u;
            if (max_osr < 1u)  max_osr = 1u;
            if (max_osr > 64u) max_osr = 64u;
            eff_osr = (s_req_osr == 0u) ? max_osr : s_req_osr;
            if (eff_osr < 1u)       eff_osr = 1u;
            if (eff_osr > max_osr)  eff_osr = max_osr;
            if (eff_osr > 1u && period_us_x10 > 150u) {
                uint32_t span_us_x10 = (period_us_x10 > margin_us_x10 + 25u)
                                           ? (period_us_x10 - margin_us_x10 - 25u)
                                           : 0u;
                sub_cyc = (uint32_t)(((uint64_t)(span_us_x10 / (eff_osr - 1u)) * mhz) / 10ull);
            }
        }
        res->eff_osr = eff_osr;

        /* Disable interrupts briefly only for short high-rate bursts (< 20 ms) to minimize jitter */
        const bool lock_irq = (use_ll && (rate_hz == 0 || rate_hz >= 100000u) && count <= 16384u);
        portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
        if (lock_irq) {
            portENTER_CRITICAL(&mux);
        }

        t_start_us = esp_timer_get_time();
        uint32_t next_cyc = esp_cpu_get_cycle_count();
        uint32_t prev_cyc = next_cyc;

        for (uint32_t i = 0; i < count; ++i) {
            if (period_cycles > 0 && i > 0) {
                next_cyc += period_cycles;
                int32_t rem = (int32_t)(next_cyc - esp_cpu_get_cycle_count());
                if (rem < 0) {
                    dropped++;
                    next_cyc = esp_cpu_get_cycle_count();
                } else {
                    while ((int32_t)(next_cyc - esp_cpu_get_cycle_count()) > 0) {}
                }
            }

            uint16_t ci = 0, cv = 0;
            uint32_t c_conv = 0;
            if (use_ll && eff_osr > 1u) {
                uint32_t sum_i = 0, sum_v = 0;
                uint32_t sub_next = esp_cpu_get_cycle_count();
                for (uint32_t k = 0; k < eff_osr; ++k) {
                    if (k > 0 && sub_cyc > 0) {
                        sub_next += sub_cyc;
                        while ((int32_t)(sub_next - esp_cpu_get_cycle_count()) > 0) {}
                    }
                    if (!wait_both_rvs_high(rvs_mask, rvs_timeout_cycles)) {
                        timeouts++;
                    }
                    uint32_t c_cs_low = esp_cpu_get_cycle_count();
                    GPIO.out_w1tc = cs_mask;
                    hw_i->dma_int_clr.trans_done = 1;
                    hw_v->dma_int_clr.trans_done = 1;
                    spi_ll_user_start(hw_i);
                    spi_ll_user_start(hw_v);
                    while (!spi_ll_usr_is_done(hw_i) || !spi_ll_usr_is_done(hw_v)) {}
                    uint32_t wi = hw_i->data_buf[0];
                    uint32_t wv = hw_v->data_buf[0];
                    sum_i += (uint32_t)(((wi & 0xFFu) << 8) | ((wi >> 8) & 0xFFu));
                    sum_v += (uint32_t)(((wv & 0xFFu) << 8) | ((wv >> 8) & 0xFFu));
                    while ((uint32_t)(esp_cpu_get_cycle_count() - c_cs_low) < acq_min_cycles) {}
                    if (k == 0) c_conv = esp_cpu_get_cycle_count();
                    GPIO.out_w1ts = cs_mask;
                }
                ci = (uint16_t)((sum_i + (eff_osr >> 1)) / eff_osr);
                cv = (uint16_t)((sum_v + (eff_osr >> 1)) / eff_osr);
            } else {
                if (!wait_both_rvs_high(rvs_mask, rvs_timeout_cycles)) {
                    timeouts++;
                }

                uint32_t c_cs_low = esp_cpu_get_cycle_count();
                GPIO.out_w1tc = cs_mask;

                if (use_ll) {
                    hw_i->dma_int_clr.trans_done = 1;
                    hw_v->dma_int_clr.trans_done = 1;
                    spi_ll_user_start(hw_i);
                    spi_ll_user_start(hw_v);
                    while (!spi_ll_usr_is_done(hw_i) || !spi_ll_usr_is_done(hw_v)) {}
                    uint32_t wi = hw_i->data_buf[0];
                    uint32_t wv = hw_v->data_buf[0];
                    ci = (uint16_t)(((wi & 0xFFu) << 8) | ((wi >> 8) & 0xFFu));
                    cv = (uint16_t)(((wv & 0xFFu) << 8) | ((wv >> 8) & 0xFFu));
                } else {
                    spi_device_polling_start(adc_i->spi_dev, &ti, portMAX_DELAY);
                    spi_device_polling_start(adc_v->spi_dev, &tv, portMAX_DELAY);
                    spi_device_polling_end(adc_i->spi_dev, portMAX_DELAY);
                    spi_device_polling_end(adc_v->spi_dev, portMAX_DELAY);
                    ci = ads8681w_decode_esp_dio16(ti.rx_data);
                    cv = ads8681w_decode_esp_dio16(tv.rx_data);
                }

                /* Enforce minimum acquisition window (tacq >= 335 ns) from CS falling edge */
                while ((uint32_t)(esp_cpu_get_cycle_count() - c_cs_low) < acq_min_cycles) {}

                /* Launch NEXT conversion simultaneously on both ADCs */
                c_conv = esp_cpu_get_cycle_count();
                GPIO.out_w1ts = cs_mask;
            }

            if (i == 0) {
                next_cyc = c_conv;
            } else {
                uint32_t dt = (uint32_t)(c_conv - prev_cyc);
                if (dt < min_dt_cyc) min_dt_cyc = dt;
                if (dt > max_dt_cyc) max_dt_cyc = dt;
            }
            prev_cyc = c_conv;

            s_buf[i].current_code = ci;
            s_buf[i].voltage_code = cv;
        }

        t_end_us = esp_timer_get_time();
        if (lock_irq) {
            portEXIT_CRITICAL(&mux);
        }

        spi_device_release_bus(adc_v->spi_dev);
        spi_device_release_bus(adc_i->spi_dev);

        /* Safely return both ADCs to bit-bang single-SDO so register commands always work */
        ads8681w_exit_spi(adc_i);
        ads8681w_exit_spi(adc_v);
    }

    s_last_count = count;
    uint32_t elapsed_us = (uint32_t)((t_end_us > t_start_us) ? (t_end_us - t_start_us) : 1);

    res->elapsed_us       = elapsed_us;
    res->achieved_rate_hz = (uint32_t)(((uint64_t)count * 1000000u) / elapsed_us);
    res->dropped_samples  = dropped;
    res->rvs_timeouts     = timeouts;
    res->iv_skew_ns       = skew_ns;
    res->min_period_ns    = (count > 1) ? (uint32_t)(((uint64_t)min_dt_cyc * 1000u) / mhz) : 0u;
    res->max_period_ns    = (count > 1) ? (uint32_t)(((uint64_t)max_dt_cyc * 1000u) / mhz) : 0u;

    compute_stats(s_buf, count, true,  res->i_range_reg, cal, &res->current);
    compute_stats(s_buf, count, false, res->v_range_reg, cal, &res->voltage);
    return ESP_OK;
}

void sigcap_capture_print_summary(const sigcap_capture_result_t *res, const sigcap_cal_t *cal)
{
    if (!res || !cal) return;
    printf("Capture Summary [%s, SCLK=%.2f MHz, buf=%s]:\n",
           sigcap_capture_mode_name(res->mode),
           (double)res->sclk_hz / 1e6,
           res->buffer_in_psram ? "PSRAM" : "INTERNAL");
    printf("  Samples    : %" PRIu32 " pairs in %" PRIu32 " us\n", res->sample_count, res->elapsed_us);
    printf("  Rate       : req=%" PRIu32 " Hz, achieved=%" PRIu32 " Hz (dropped=%" PRIu32 ", rvs_tmo=%" PRIu32 ")\n",
           res->requested_rate_hz, res->achieved_rate_hz, res->dropped_samples, res->rvs_timeouts);
    printf("  Period/Skew: min=%" PRIu32 " ns, max=%" PRIu32 " ns, I->V skew=%" PRId32 " ns\n",
           res->min_period_ns, res->max_period_ns, res->iv_skew_ns);
    printf("  Current(U7): range=%s | mean=%.1f (min=%u max=%u std=%.2f) | ADC=%.3f mV (noise=%.1f uVrms) | %.4f A (AC=%.4f Arms)\n",
           ads8681w_range_name((uint8_t)res->i_range_reg),
           res->current.mean_code, res->current.min_code, res->current.max_code, res->current.std_code,
           res->current.mean_adc_mv, res->current.rms_noise_uv,
           res->current.mean_eng, res->current.ac_rms_eng);
    printf("  Voltage(U8): range=%s | mean=%.1f (min=%u max=%u std=%.2f) | ADC=%.3f mV (noise=%.1f uVrms) | %.3f V (AC=%.3f Vrms)\n",
           ads8681w_range_name((uint8_t)res->v_range_reg),
           res->voltage.mean_code, res->voltage.min_code, res->voltage.max_code, res->voltage.std_code,
           res->voltage.mean_adc_mv, res->voltage.rms_noise_uv,
           res->voltage.mean_eng, res->voltage.ac_rms_eng);
}

esp_err_t sigcap_capture_export_csv(const sigcap_capture_result_t *res, const sigcap_cal_t *cal)
{
    if (!res || !cal || !s_buf || s_last_count == 0) return ESP_ERR_INVALID_STATE;

    const double i_span = ads8681w_range_span_volts((uint8_t)res->i_range_reg, SIGCAP_ADC_VREF_V);
    const double v_span = ads8681w_range_span_volts((uint8_t)res->v_range_reg, SIGCAP_ADC_VREF_V);

    printf("BEGIN_SIGCAP_CSV\n");
    printf("# board=%s rev=%s fw=%s idf=%s\n",
           SIGCAP_BOARD_NAME, SIGCAP_BOARD_REV, SIGCAP_FW_VERSION, esp_get_idf_version());
    printf("# mode=%s sclk_hz=%" PRIu32 " count=%" PRIu32 " req_hz=%" PRIu32 " ach_hz=%" PRIu32 " dropped=%" PRIu32 " skew_ns=%" PRId32 "\n",
           sigcap_capture_mode_name(res->mode), res->sclk_hz, res->sample_count,
           res->requested_rate_hz, res->achieved_rate_hz, res->dropped_samples, res->iv_skew_ns);
    printf("# i_range=0x%04X v_range=0x%04X cal_valid=%u cal_ver=%u\n",
           res->i_range_reg, res->v_range_reg, cal->valid ? 1u : 0u, cal->version);
    printf("# i_cal=(zero=%.3f,v_per_a=%.9f,pol=%+.0f) v_cal=(zero=%.3f,v_per_v=%.9f,pol=%+.0f)\n",
           cal->i_zero_code, cal->i_v_per_a, cal->i_polarity,
           cal->v_zero_code, cal->v_v_per_v, cal->v_polarity);
    printf("index,i_code,v_code,i_amps,v_volts\n");

    for (uint32_t i = 0; i < s_last_count; ++i) {
        uint16_t ci = s_buf[i].current_code;
        uint16_t cv = s_buf[i].voltage_code;
        double ia = sigcap_code_to_units(ci, cal->i_zero_code, i_span, cal->i_v_per_a, cal->i_polarity);
        double vv = sigcap_code_to_units(cv, cal->v_zero_code, v_span, cal->v_v_per_v, cal->v_polarity);
        printf("%" PRIu32 ",%u,%u,%.6f,%.4f\n", i, ci, cv, ia, vv);
        if ((i & 0xFFu) == 0) {
            vTaskDelay(1); /* Keep USB Serial/JTAG TX FIFO flowing cleanly */
        }
    }
    printf("END_SIGCAP_CSV\n");
    return ESP_OK;
}

esp_err_t sigcap_capture_export_b64(const sigcap_capture_result_t *res, const sigcap_cal_t *cal)
{
    if (!res || !cal || !s_buf || s_last_count == 0) return ESP_ERR_INVALID_STATE;

    sigcap_bin_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic             = SIGCAP_BIN_MAGIC;
    hdr.header_bytes      = (uint16_t)sizeof(hdr);
    hdr.format_version    = SIGCAP_BIN_VERSION;
    hdr.sample_count      = s_last_count;
    hdr.requested_rate_hz = res->requested_rate_hz;
    hdr.achieved_rate_hz  = res->achieved_rate_hz;
    hdr.dropped_samples   = res->dropped_samples;
    hdr.iv_skew_ns        = res->iv_skew_ns;
    hdr.i_range_reg       = res->i_range_reg;
    hdr.v_range_reg       = res->v_range_reg;
    hdr.capture_mode      = (uint8_t)res->mode;
    hdr.flags             = cal->valid ? 1u : 0u;
    hdr.cal_version       = cal->version;
    hdr.i_zero_code       = (float)cal->i_zero_code;
    hdr.i_v_per_a         = (float)cal->i_v_per_a;
    hdr.i_polarity        = (float)cal->i_polarity;
    hdr.v_zero_code       = (float)cal->v_zero_code;
    hdr.v_v_per_v         = (float)cal->v_v_per_v;
    hdr.v_polarity        = (float)cal->v_polarity;
    hdr.payload_crc32     = sigcap_crc32(0u, s_buf, (size_t)s_last_count * sizeof(sigcap_sample_pair_t));
    hdr.header_crc32      = sigcap_crc32(0u, &hdr, sizeof(hdr) - sizeof(hdr.header_crc32));

    printf("BEGIN_SIGCAP_B64\n");

    /* Emit header in base64 */
    unsigned char b64_line[128];
    size_t olen = 0;
    mbedtls_base64_encode(b64_line, sizeof(b64_line), &olen, (const unsigned char *)&hdr, sizeof(hdr));
    b64_line[olen] = '\0';
    printf("HDR:%s\n", (char *)b64_line);

    /* Stream payload in 48-byte (12 sample pair) chunks -> 64 base64 chars/line */
    const uint8_t *raw = (const uint8_t *)s_buf;
    size_t total_bytes = (size_t)s_last_count * sizeof(sigcap_sample_pair_t);
    size_t off = 0;
    uint32_t lines = 0;
    while (off < total_bytes) {
        size_t chunk = total_bytes - off;
        if (chunk > 48u) chunk = 48u;
        mbedtls_base64_encode(b64_line, sizeof(b64_line), &olen, raw + off, chunk);
        b64_line[olen] = '\0';
        printf("D:%s\n", (char *)b64_line);
        off += chunk;
        lines++;
        if ((lines & 0x3Fu) == 0) {
            vTaskDelay(1);
        }
    }
    printf("END_SIGCAP_B64\n");
    return ESP_OK;
}
