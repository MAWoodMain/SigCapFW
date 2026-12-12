#include "sigcap_stream.h"
#include "sigcap_board.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gptimer.h"
#include "driver/spi_master.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/spi_ll.h"
#include "soc/gpio_struct.h"
#include "soc/spi_struct.h"

static const char *TAG = "sigcap_stream";

/* 8192 pairs = 32 KiB in internal RAM (1.6 s jitter buffer @ 5 kSPS, 0.4 s @ 20 kSPS) */
#define STREAM_RING_CAP   8192u
#define STREAM_RING_MASK  (STREAM_RING_CAP - 1u)

struct sigcap_stream_ctx {
    ads8681w_t *adc_i;
    ads8681w_t *adc_v;
    uint32_t    period_us;
    uint32_t    eff_rate_hz;
    int         sclk_hz;

    sigcap_sample_pair_t *ring;
    atomic_uint_least32_t wr_idx;
    atomic_uint_least32_t rd_idx;
    atomic_uint_least32_t drop_total;
    atomic_bool           stop_req;
    atomic_bool           failed;

    TaskHandle_t      c1_task;
    gptimer_handle_t  timer;
    SemaphoreHandle_t ready_sem;
    SemaphoreHandle_t done_sem;
    esp_err_t         init_err;

    uint32_t last_drop_reported;
    int64_t  last_read_us;
};

static inline spi_dev_t *host_to_hw(spi_host_device_t host)
{
    return (host == SPI2_HOST) ? &GPSPI2 : &GPSPI3;
}

static bool IRAM_ATTR stream_timer_cb(gptimer_handle_t timer,
                                      const gptimer_alarm_event_data_t *edata,
                                      void *user_ctx)
{
    (void)timer;
    (void)edata;
    sigcap_stream_ctx_t *ctx = (sigcap_stream_ctx_t *)user_ctx;
    BaseType_t hpw = pdFALSE;
    if (ctx->c1_task) {
        vTaskNotifyGiveFromISR(ctx->c1_task, &hpw);
    }
    return hpw == pdTRUE;
}

static inline void wait_both_rvs_high(uint32_t rvs_mask, uint32_t timeout_cycles)
{
    uint32_t start = esp_cpu_get_cycle_count();
    while ((GPIO.in & rvs_mask) != rvs_mask) {
        if ((uint32_t)(esp_cpu_get_cycle_count() - start) > timeout_cycles) {
            break;
        }
    }
}

static void stream_core1_task(void *arg)
{
    sigcap_stream_ctx_t *ctx = (sigcap_stream_ctx_t *)arg;
    ads8681w_t *ai = ctx->adc_i;
    ads8681w_t *av = ctx->adc_v;

    esp_err_t err = ads8681w_enter_spi_2sdo_dio(ai, ctx->sclk_hz);
    if (err == ESP_OK) {
        err = ads8681w_enter_spi_2sdo_dio(av, ctx->sclk_hz);
    }
    if (err != ESP_OK) {
        ctx->init_err = err;
        atomic_store(&ctx->failed, true);
        xSemaphoreGive(ctx->ready_sem);
        xSemaphoreGive(ctx->done_sem);
        vTaskDelete(NULL);
        return;
    }

    spi_device_acquire_bus(ai->spi_dev, portMAX_DELAY);
    spi_device_acquire_bus(av->spi_dev, portMAX_DELAY);

    const uint32_t cs_mask  = (1u << ai->cfg.gpio_cs) | (1u << av->cfg.gpio_cs);
    const uint32_t rvs_mask = (1u << ai->cfg.gpio_rvs) | (1u << av->cfg.gpio_rvs);
    const uint32_t mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    const uint32_t rvs_timeout_cycles = mhz * 20u; /* 20 us */
    const uint32_t acq_min_cycles     = (uint32_t)((360ull * mhz + 999ull) / 1000ull);

    /* Prime both SPI peripherals in DIO 16-bit RX mode */
    spi_transaction_t ti, tv;
    memset(&ti, 0, sizeof(ti));
    memset(&tv, 0, sizeof(tv));
    ti.flags    = SPI_TRANS_MODE_DIO | SPI_TRANS_USE_RXDATA;
    ti.length   = 0;
    ti.rxlength = 16;
    tv          = ti;

    for (int p = 0; p < 2; ++p) {
        wait_both_rvs_high(rvs_mask, rvs_timeout_cycles);
        GPIO.out_w1tc = cs_mask;
        spi_device_polling_start(ai->spi_dev, &ti, portMAX_DELAY);
        spi_device_polling_start(av->spi_dev, &tv, portMAX_DELAY);
        spi_device_polling_end(ai->spi_dev, portMAX_DELAY);
        spi_device_polling_end(av->spi_dev, portMAX_DELAY);
        uint32_t t_acq = esp_cpu_get_cycle_count();
        while ((uint32_t)(esp_cpu_get_cycle_count() - t_acq) < acq_min_cycles) {}
        GPIO.out_w1ts = cs_mask;
    }

    /* Configure 1 MHz hardware gptimer on Core 1 for exact gapless pacing */
    gptimer_config_t tcfg = {
        .clk_src       = GPTIMER_CLK_SRC_DEFAULT,
        .direction     = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000u,
    };
    err = gptimer_new_timer(&tcfg, &ctx->timer);
    if (err == ESP_OK) {
        gptimer_alarm_config_t acfg = {
            .alarm_count = ctx->period_us,
            .reload_count = 0,
            .flags.auto_reload_on_alarm = true,
        };
        err = gptimer_set_alarm_action(ctx->timer, &acfg);
    }
    if (err == ESP_OK) {
        gptimer_event_callbacks_t cbs = {.on_alarm = stream_timer_cb};
        err = gptimer_register_event_callbacks(ctx->timer, &cbs, ctx);
    }
    if (err == ESP_OK) err = gptimer_enable(ctx->timer);
    if (err == ESP_OK) err = gptimer_start(ctx->timer);

    if (err != ESP_OK) {
        if (ctx->timer) {
            gptimer_disable(ctx->timer);
            gptimer_del_timer(ctx->timer);
            ctx->timer = NULL;
        }
        spi_device_release_bus(av->spi_dev);
        spi_device_release_bus(ai->spi_dev);
        ads8681w_exit_spi(av);
        ads8681w_exit_spi(ai);
        ctx->init_err = err;
        atomic_store(&ctx->failed, true);
        xSemaphoreGive(ctx->ready_sem);
        xSemaphoreGive(ctx->done_sem);
        vTaskDelete(NULL);
        return;
    }

    ctx->init_err = ESP_OK;
    xSemaphoreGive(ctx->ready_sem);

    spi_dev_t *hw_i = host_to_hw(ai->cfg.spi_host);
    spi_dev_t *hw_v = host_to_hw(av->cfg.spi_host);

    while (!atomic_load_explicit(&ctx->stop_req, memory_order_relaxed)) {
        uint32_t ticks = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
        if (ticks == 0) {
            continue;
        }
        if (ticks > 1u) {
            atomic_fetch_add_explicit(&ctx->drop_total, ticks - 1u, memory_order_relaxed);
        }

        wait_both_rvs_high(rvs_mask, rvs_timeout_cycles);
        uint32_t c_cs_low = esp_cpu_get_cycle_count();
        GPIO.out_w1tc = cs_mask;

        hw_i->dma_int_clr.trans_done = 1;
        hw_v->dma_int_clr.trans_done = 1;
        spi_ll_user_start(hw_i);
        spi_ll_user_start(hw_v);
        while (!spi_ll_usr_is_done(hw_i) || !spi_ll_usr_is_done(hw_v)) {}

        uint32_t wi = hw_i->data_buf[0];
        uint32_t wv = hw_v->data_buf[0];
        uint16_t ci = (uint16_t)(((wi & 0xFFu) << 8) | ((wi >> 8) & 0xFFu));
        uint16_t cv = (uint16_t)(((wv & 0xFFu) << 8) | ((wv >> 8) & 0xFFu));

        while ((uint32_t)(esp_cpu_get_cycle_count() - c_cs_low) < acq_min_cycles) {}
        GPIO.out_w1ts = cs_mask;

        uint32_t wr = atomic_load_explicit(&ctx->wr_idx, memory_order_relaxed);
        uint32_t rd = atomic_load_explicit(&ctx->rd_idx, memory_order_acquire);
        if ((wr - rd) < STREAM_RING_CAP) {
            ctx->ring[wr & STREAM_RING_MASK].current_code = ci;
            ctx->ring[wr & STREAM_RING_MASK].voltage_code = cv;
            atomic_store_explicit(&ctx->wr_idx, wr + 1u, memory_order_release);
        } else {
            atomic_fetch_add_explicit(&ctx->drop_total, 1u, memory_order_relaxed);
        }
    }

    gptimer_stop(ctx->timer);
    gptimer_disable(ctx->timer);
    gptimer_del_timer(ctx->timer);
    ctx->timer = NULL;

    spi_device_release_bus(av->spi_dev);
    spi_device_release_bus(ai->spi_dev);
    ads8681w_exit_spi(av);
    ads8681w_exit_spi(ai);

    xSemaphoreGive(ctx->done_sem);
    vTaskDelete(NULL);
}

esp_err_t sigcap_stream_start(ads8681w_t *adc_i,
                              ads8681w_t *adc_v,
                              uint32_t rate_hz,
                              uint32_t sclk_hz,
                              sigcap_stream_ctx_t **out_ctx,
                              uint32_t *out_eff_hz)
{
    if (!adc_i || !adc_v || !out_ctx) return ESP_ERR_INVALID_ARG;
    if (rate_hz < 500u)   rate_hz = 500u;
    if (rate_hz > 25000u) rate_hz = 25000u;
    if (sclk_hz < 1000000u || sclk_hz > 26666667u) sclk_hz = 20000000u;

    uint32_t period_us = (1000000u + rate_hz / 2u) / rate_hz;
    if (period_us < 40u) period_us = 40u;
    uint32_t eff_hz = (1000000u + period_us / 2u) / period_us;

    sigcap_stream_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return ESP_ERR_NO_MEM;

    ctx->ring = heap_caps_malloc(STREAM_RING_CAP * sizeof(sigcap_sample_pair_t),
                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!ctx->ring) {
        ctx->ring = heap_caps_malloc(STREAM_RING_CAP * sizeof(sigcap_sample_pair_t),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    ctx->ready_sem = xSemaphoreCreateBinary();
    ctx->done_sem  = xSemaphoreCreateBinary();
    if (!ctx->ring || !ctx->ready_sem || !ctx->done_sem) {
        if (ctx->ring) free(ctx->ring);
        if (ctx->ready_sem) vSemaphoreDelete(ctx->ready_sem);
        if (ctx->done_sem) vSemaphoreDelete(ctx->done_sem);
        free(ctx);
        return ESP_ERR_NO_MEM;
    }

    ctx->adc_i       = adc_i;
    ctx->adc_v       = adc_v;
    ctx->period_us   = period_us;
    ctx->eff_rate_hz = eff_hz;
    ctx->sclk_hz     = (int)sclk_hz;
    ctx->last_read_us = esp_timer_get_time();

    atomic_init(&ctx->wr_idx, 0u);
    atomic_init(&ctx->rd_idx, 0u);
    atomic_init(&ctx->drop_total, 0u);
    atomic_init(&ctx->stop_req, false);
    atomic_init(&ctx->failed, false);

    BaseType_t ok = xTaskCreatePinnedToCore(stream_core1_task, "stream_c1", 4096, ctx,
                                            configMAX_PRIORITIES - 3, &ctx->c1_task, 1);
    if (ok != pdPASS) {
        free(ctx->ring);
        vSemaphoreDelete(ctx->ready_sem);
        vSemaphoreDelete(ctx->done_sem);
        free(ctx);
        return ESP_ERR_NO_MEM;
    }

    xSemaphoreTake(ctx->ready_sem, portMAX_DELAY);
    if (ctx->init_err != ESP_OK) {
        esp_err_t err = ctx->init_err;
        xSemaphoreTake(ctx->done_sem, pdMS_TO_TICKS(1000));
        free(ctx->ring);
        vSemaphoreDelete(ctx->ready_sem);
        vSemaphoreDelete(ctx->done_sem);
        free(ctx);
        return err;
    }

    ESP_LOGI(TAG, "Continuous stream started on Core 1: %u Hz (period=%u us, ring=%u pairs)",
             (unsigned)eff_hz, (unsigned)period_us, (unsigned)STREAM_RING_CAP);
    *out_ctx = ctx;
    if (out_eff_hz) *out_eff_hz = eff_hz;
    return ESP_OK;
}

uint32_t sigcap_stream_read(sigcap_stream_ctx_t *ctx,
                            sigcap_sample_pair_t *dst,
                            uint32_t want_pairs,
                            uint32_t timeout_ms,
                            uint16_t *out_dropped,
                            uint32_t *out_achieved_hz)
{
    if (!ctx || !dst || want_pairs == 0) return 0;

    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
    uint32_t rd = atomic_load_explicit(&ctx->rd_idx, memory_order_relaxed);

    while (true) {
        uint32_t wr = atomic_load_explicit(&ctx->wr_idx, memory_order_acquire);
        uint32_t avail = wr - rd;
        if (avail >= want_pairs) {
            uint32_t idx = rd & STREAM_RING_MASK;
            uint32_t first = STREAM_RING_CAP - idx;
            if (first >= want_pairs) {
                memcpy(dst, &ctx->ring[idx], want_pairs * sizeof(sigcap_sample_pair_t));
            } else {
                memcpy(dst, &ctx->ring[idx], first * sizeof(sigcap_sample_pair_t));
                memcpy(dst + first, &ctx->ring[0], (want_pairs - first) * sizeof(sigcap_sample_pair_t));
            }
            atomic_store_explicit(&ctx->rd_idx, rd + want_pairs, memory_order_release);

            uint32_t cur_drops = atomic_load_explicit(&ctx->drop_total, memory_order_relaxed);
            uint32_t delta_drops = cur_drops - ctx->last_drop_reported;
            ctx->last_drop_reported = cur_drops;
            if (out_dropped) {
                *out_dropped = (delta_drops > 65535u) ? 65535u : (uint16_t)delta_drops;
            }

            int64_t now_us = esp_timer_get_time();
            int64_t dt_us = now_us - ctx->last_read_us;
            ctx->last_read_us = now_us;
            if (out_achieved_hz) {
                *out_achieved_hz = (dt_us > 1000)
                    ? (uint32_t)(((uint64_t)want_pairs * 1000000ull) / (uint64_t)dt_us)
                    : ctx->eff_rate_hz;
            }
            return want_pairs;
        }
        if (atomic_load_explicit(&ctx->failed, memory_order_relaxed) ||
            esp_timer_get_time() >= deadline) {
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

void sigcap_stream_stop(sigcap_stream_ctx_t *ctx)
{
    if (!ctx) return;
    atomic_store_explicit(&ctx->stop_req, true, memory_order_release);
    if (ctx->c1_task) {
        xTaskNotifyGive(ctx->c1_task);
    }
    xSemaphoreTake(ctx->done_sem, pdMS_TO_TICKS(2000));
    ESP_LOGI(TAG, "Continuous stream stopped (total drops=%u)",
             (unsigned)atomic_load_explicit(&ctx->drop_total, memory_order_relaxed));
    free(ctx->ring);
    vSemaphoreDelete(ctx->ready_sem);
    vSemaphoreDelete(ctx->done_sem);
    free(ctx);
}
