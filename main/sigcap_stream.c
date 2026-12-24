#include "sigcap_stream.h"

#include "driver/spi_master.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/spi_ll.h"
#include "sigcap_board.h"
#include "sigcap_capture.h"
#include "sigcap_gaps.h"
#include "sigcap_recovery.h"
#include "sigcap_telemetry.h"
#include "soc/gpio_struct.h"
#include "soc/spi_struct.h"
#include "xtensa/xtruntime.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "sigcap_stream";

/*
 * Dual-core lock-free SPSC ring architecture for high-rate 0-drop gapless streaming:
 *   Core 1 (100% IRAM + Internal SRAM only — ZERO Flash/PSRAM traffic, ZERO ISR dispatch overhead):
 *     - Dedicated IRAM ccount-paced polling loop reads both ADS8681W ADCs via LL-2SDO (~2.2 us)
 *       and writes sample pairs directly into Stage-1 16384-pair (64 KiB) Internal-SRAM ring.
 *     - Core-1 IDLE task is temporarily unsubscribed from TWDT during active stream and
 *       restored cleanly on stop so recordings can run indefinitely with zero watchdog trips.
 *   Core 0 (all Flash / PSRAM / Wi-Fi / LwIP / HTTP):
 *     - High-priority Core-0 drainer moves Stage-1 Internal-SRAM -> Stage-2 1 MiB PSRAM ring.
 *     - HTTP handler reads contiguous chunks from Stage-2 PSRAM ring and streams over TCP.
 */
#define SRAM_GAPS 1024u
#define PSRAM_GAPS 8192u
#define SRAM_RING_CAP    16384u
#define SRAM_RING_MASK   (SRAM_RING_CAP - 1u)
#define STREAM_MAX_RATE_HZ 320000u

static sigcap_stream_stats_t s_last_stats = {0};

struct sigcap_stream_ctx {
    ads8681w_t *adc_i;
    ads8681w_t *adc_v;
    spi_dev_t  *hw_i;
    spi_dev_t  *hw_v;
    uint32_t    cs_mask;
    uint32_t    rvs_mask;
    uint32_t    rvs_timeout_cycles;
    uint32_t    acq_min_cycles;
    uint32_t    period_ticks_10mhz;
    uint32_t    period_cycles;
    uint32_t    max_ok_cycles;
    uint32_t    eff_rate_hz;
    uint32_t    osr;
    uint32_t    sub_period_cycles;
    int         sclk_hz;

    /* Stage 1: Core-1 IRAM ISR -> Core-0 drainer (Internal SRAM) */
    sigcap_sample_pair_t *sram_ring;
    atomic_uint_least32_t sram_wr;
    atomic_uint_least32_t sram_rd;

    /* Stage 2: Core-0 drainer -> Core-0 HTTP sender (PSRAM, power-of-2 cap) */
    sigcap_sample_pair_t *psram_ring;
    uint32_t              psram_cap;
    uint32_t              psram_mask;
    atomic_uint_least32_t psram_wr;
    atomic_uint_least32_t psram_rd;

    /* ISR timing / granular drop tracking */
    uint32_t              prev_isr_cyc;
    bool                  has_prev_isr;
    uint32_t              max_isr_cyc;
    uint32_t              max_dt_cyc;
    uint32_t              samples_produced;
    uint32_t              sram_peak;
    uint32_t              psram_peak;
    atomic_uint_least32_t drop_late;
    atomic_uint_least32_t drop_rvs;
    atomic_uint_least32_t drop_sram;
    atomic_uint_least32_t drop_psram;
    sigcap_gaps_t sram_gaps;
    sigcap_gaps_t psram_gaps;
    atomic_bool           stop_req;
    atomic_bool           failed;

    TaskHandle_t      c1_task;
    TaskHandle_t      c0_drain_task;
    SemaphoreHandle_t ready_sem;
    bool spi_stuck;
    SemaphoreHandle_t c1_done_sem;
    SemaphoreHandle_t c0_done_sem;
    esp_err_t         init_err;

    int64_t  last_read_us;
};

static inline spi_dev_t *host_to_hw(spi_host_device_t host)
{
    return (host == SPI2_HOST) ? &GPSPI2 : &GPSPI3;
}

/*
 * Dedicated IRAM ccount-paced sampling loop pinned to Core 1.
 * Eliminates gptimer ISR entry/exit latency (~2.5-3.0 us/sample) so Core 1 can sustain
 * 200-350+ kSPS with 0 late drops and higher OSR at 80-160 kSPS.
 */
static void IRAM_ATTR stream_core1_poll_loop(sigcap_stream_ctx_t *ctx)
{
    spi_dev_t *const hw_i = ctx->hw_i;
    spi_dev_t *const hw_v = ctx->hw_v;
    const uint32_t cs_mask = ctx->cs_mask;
    const uint32_t rvs_mask = ctx->rvs_mask;
    const uint32_t rvs_timeout_cyc = ctx->rvs_timeout_cycles;
    const uint32_t acq_min_cyc = ctx->acq_min_cycles;
    const uint32_t period_cyc = ctx->period_cycles;
    const uint32_t osr = ctx->osr;
    const uint32_t sub_cyc = ctx->sub_period_cycles;
    sigcap_sample_pair_t *const sram_ring = ctx->sram_ring;

    /*
     * Mask low/medium-priority interrupts (levels 1..XCHAL_EXCM_LEVEL, including Core-1 1 kHz SysTick)
     * so Core 1 has deterministic cycle-accurate timing with zero 1 kHz preemption jitter.
     * High-priority Level-4 interrupts (e.g. esp_ipc_isr for cross-core Flash cache sync) remain active,
     * and Core 0 continues feeding the hardware interrupt watchdog (CONFIG_ESP_INT_WDT_CHECK_CPU1=n).
     */
    const unsigned prev_intlevel = XTOS_SET_INTLEVEL(XCHAL_EXCM_LEVEL);

    uint32_t next_cyc = esp_cpu_get_cycle_count() + period_cyc;
    uint32_t prev_cyc = 0;
    bool has_prev = false;
    uint32_t max_isr_cyc = 0;
    uint32_t max_dt_cyc = 0;
    uint32_t pending = 0;
    uint32_t produced = 0;
    uint32_t sram_peak = 0;

    while (!atomic_load_explicit(&ctx->stop_req, memory_order_relaxed)) {
        /* Phase-locked wait for scheduled sample cycle */
        uint32_t now = esp_cpu_get_cycle_count();
        while ((int32_t)(next_cyc - now) > 0) {
            if (atomic_load_explicit(&ctx->stop_req, memory_order_relaxed)) {
                goto done;
            }
            now = esp_cpu_get_cycle_count();
        }

        /* Check if we fell >= 1 full sample period behind schedule (genuine missed slot) */
        uint32_t late_cyc = now - next_cyc;
        if (late_cyc >= period_cyc) {
            uint32_t missed = late_cyc / period_cyc;
            atomic_fetch_add_explicit(&ctx->drop_late, missed, memory_order_relaxed);
            pending = gaps_add(pending, missed);
            next_cyc += missed * period_cyc;
        }
        next_cyc += period_cyc;

        if (has_prev) {
            uint32_t dt_cyc = now - prev_cyc;
            if (dt_cyc > max_dt_cyc) max_dt_cyc = dt_cyc;
        }
        prev_cyc = now;
        has_prev = true;

        uint32_t sum_i = 0;
        uint32_t sum_v = 0;
        uint32_t sub_next = now;
        bool rvs_err = false;

        for (uint32_t k = 0; k < osr; ++k) {
            if (k > 0 && sub_cyc > 0) {
                sub_next += sub_cyc;
                while ((int32_t)(sub_next - esp_cpu_get_cycle_count()) > 0) {}
            }

            uint32_t t_rvs = esp_cpu_get_cycle_count();
            while ((GPIO.in & rvs_mask) != rvs_mask) {
                if ((uint32_t)(esp_cpu_get_cycle_count() - t_rvs) > rvs_timeout_cyc) {
                    atomic_fetch_add_explicit(&ctx->drop_rvs, 1u, memory_order_relaxed);
                    pending = gaps_add(pending, 1u);
                    rvs_err = true;
                    break;
                }
            }
            if (rvs_err) break;

            uint32_t c_cs_low = esp_cpu_get_cycle_count();
            GPIO.out_w1tc = cs_mask;

            hw_i->dma_int_clr.trans_done = 1;
            hw_v->dma_int_clr.trans_done = 1;
            spi_ll_user_start(hw_i);
            spi_ll_user_start(hw_v);
            while (!spi_ll_usr_is_done(hw_i) || !spi_ll_usr_is_done(hw_v))
            {
                /* Core 1 masks its tick here. Use the cycle counter even if neither SPI unit responds. */
                if (esp_cpu_get_cycle_count() - c_cs_low > CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 100u)
                {
                    GPIO.out_w1ts = cs_mask;
                    ctx->spi_stuck = true;
                    atomic_store_explicit(&ctx->failed, true, memory_order_release);
                    goto done;
                }
            }

            uint32_t wi = hw_i->data_buf[0];
            uint32_t wv = hw_v->data_buf[0];
            sum_i += (uint32_t)(((wi & 0xFFu) << 8) | ((wi >> 8) & 0xFFu));
            sum_v += (uint32_t)(((wv & 0xFFu) << 8) | ((wv >> 8) & 0xFFu));

            /* Enforce minimum tacq >= 350 ns from CS falling edge, then launch next conversion */
            while ((uint32_t)(esp_cpu_get_cycle_count() - c_cs_low) < acq_min_cyc) {}
            GPIO.out_w1ts = cs_mask;
        }
        if (rvs_err) continue;

        uint16_t ci = (osr == 1u) ? (uint16_t)sum_i : (uint16_t)((sum_i + (osr >> 1)) / osr);
        uint16_t cv = (osr == 1u) ? (uint16_t)sum_v : (uint16_t)((sum_v + (osr >> 1)) / osr);

        uint32_t wr = atomic_load_explicit(&ctx->sram_wr, memory_order_relaxed);
        uint32_t rd = atomic_load_explicit(&ctx->sram_rd, memory_order_acquire);
        uint32_t used = wr - rd;
        if (used < SRAM_RING_CAP && (pending == 0 || gaps_publish(&ctx->sram_gaps, wr, pending))) {
            pending = 0;
            sram_ring[wr & SRAM_RING_MASK].current_code = ci;
            sram_ring[wr & SRAM_RING_MASK].voltage_code = cv;
            atomic_store_explicit(&ctx->sram_wr, wr + 1u, memory_order_release);
            produced++;
            if (used + 1u > sram_peak) sram_peak = used + 1u;
        } else {
            atomic_fetch_add_explicit(&ctx->drop_sram, 1u, memory_order_relaxed);
            pending = gaps_add(pending, 1u);
        }

        uint32_t work_cyc = esp_cpu_get_cycle_count() - now;
        if (work_cyc > max_isr_cyc) max_isr_cyc = work_cyc;
    }

done:
    XTOS_RESTORE_INTLEVEL(prev_intlevel);
    ctx->max_isr_cyc = max_isr_cyc;
    ctx->max_dt_cyc = max_dt_cyc;
    ctx->samples_produced = produced;
    ctx->sram_peak = sram_peak;
}

static void report_failure(const char *stage, esp_err_t error)
{
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGE(TAG, "%s failed (%s), internal=%u largest=%u tasks=%u", stage, esp_err_to_name(error),
             (unsigned)heap_caps_get_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps),
             (unsigned)uxTaskGetNumberOfTasks());
}

/* Keep the ADC lock and the entire context until reset. Another owner could race an in-flight transfer. */
static void restart_stream_fault(const char *stage)
{
    report_failure(stage, ESP_ERR_TIMEOUT);
    esp_restart();
}

/* IDF 5.5.6 requires portMAX_DELAY for acquire and polling_start. The caller on core 0
 * supervises readiness and shutdown independently. Always finish a started transaction. */
static esp_err_t prime_pair(sigcap_stream_ctx_t *ctx)
{
    spi_transaction_t ti = {.flags = SPI_TRANS_MODE_DIO | SPI_TRANS_USE_RXDATA, .rxlength = 16};
    spi_transaction_t tv = ti;
    const uint32_t t0 = esp_cpu_get_cycle_count();
    while ((GPIO.in & ctx->rvs_mask) != ctx->rvs_mask)
    {
        if (esp_cpu_get_cycle_count() - t0 > ctx->rvs_timeout_cycles)
        {
            return ESP_ERR_TIMEOUT;
        }
    }
    GPIO.out_w1tc = ctx->cs_mask;
    const esp_err_t current = spi_device_polling_start(ctx->adc_i->spi_dev, &ti, portMAX_DELAY);
    const esp_err_t voltage = current == ESP_OK ? spi_device_polling_start(ctx->adc_v->spi_dev, &tv, portMAX_DELAY) : current;
    if (current == ESP_OK && spi_device_polling_end(ctx->adc_i->spi_dev, pdMS_TO_TICKS(100)) != ESP_OK)
    {
        restart_stream_fault("prime current");
    }
    if (voltage == ESP_OK && spi_device_polling_end(ctx->adc_v->spi_dev, pdMS_TO_TICKS(100)) != ESP_OK)
    {
        restart_stream_fault("prime voltage");
    }
    const uint32_t t_acq = esp_cpu_get_cycle_count();
    while (esp_cpu_get_cycle_count() - t_acq < ctx->acq_min_cycles)
    {
        /* Hold CS until the ADC acquisition time has elapsed. */
    }
    GPIO.out_w1ts = ctx->cs_mask;
    return voltage;
}

static esp_err_t start_sampler(sigcap_stream_ctx_t *ctx, bool *current_locked, bool *voltage_locked)
{
    esp_err_t err = ads8681w_enter_spi_2sdo_dio(ctx->adc_i, ctx->sclk_hz);
    if (err != ESP_OK)
    {
        return err;
    }
    err = ads8681w_enter_spi_2sdo_dio(ctx->adc_v, ctx->sclk_hz);
    if (err != ESP_OK)
    {
        return err;
    }
    err = spi_device_acquire_bus(ctx->adc_i->spi_dev, portMAX_DELAY);
    if (err != ESP_OK)
    {
        return err;
    }
    *current_locked = true;
    err = spi_device_acquire_bus(ctx->adc_v->spi_dev, portMAX_DELAY);
    if (err != ESP_OK)
    {
        return err;
    }
    *voltage_locked = true;
    err = prime_pair(ctx);
    return err == ESP_OK ? prime_pair(ctx) : err;
}

static void stream_core1_task(void *arg)
{
    sigcap_stream_ctx_t *ctx = arg;
    bool current_locked = false;
    bool voltage_locked = false;
    ctx->init_err = start_sampler(ctx, &current_locked, &voltage_locked);
    if (ctx->init_err == ESP_OK)
    {
        TaskHandle_t idle = xTaskGetIdleTaskHandleForCore(1);
        const bool detached = idle != NULL && esp_task_wdt_delete(idle) == ESP_OK;
        xSemaphoreGive(ctx->ready_sem);
        stream_core1_poll_loop(ctx);
        if (detached)
        {
            esp_task_wdt_add(idle);
        }
        if (ctx->spi_stuck)
        {
            restart_stream_fault("SPI completion");
        }
    }
    else
    {
        xSemaphoreGive(ctx->ready_sem);
    }

    if (voltage_locked)
    {
        spi_device_release_bus(ctx->adc_v->spi_dev);
    }
    if (current_locked)
    {
        spi_device_release_bus(ctx->adc_i->spi_dev);
    }
    /* exit_spi is a no-op for an ADC that never left bit-bang mode. */
    const esp_err_t voltage = ads8681w_exit_spi(ctx->adc_v);
    const esp_err_t current = ads8681w_exit_spi(ctx->adc_i);
    if (voltage != ESP_OK || current != ESP_OK)
    {
        report_failure("ADC restore", voltage != ESP_OK ? voltage : current);
        esp_restart();
    }
    xSemaphoreGive(ctx->c1_done_sem);
    vTaskDelete(NULL);
}

/*
 * Core-0 Stage-2 drainer task: drains 64 KiB Internal-SRAM ring into 1 MiB PSRAM ring every 2 ms.
 * Running this on Core 0 keeps 100% of PSRAM/Flash cache traffic off Core 1!
 */
static void stream_core0_drain_task(void *arg)
{
    sigcap_stream_ctx_t *ctx = (sigcap_stream_ctx_t *)arg;

    uint32_t pending = 0;
    while (!atomic_load_explicit(&ctx->stop_req, memory_order_relaxed)) {
        vTaskDelay(pdMS_TO_TICKS(2));

        uint32_t s_rd = atomic_load_explicit(&ctx->sram_rd, memory_order_relaxed);
        uint32_t s_wr = atomic_load_explicit(&ctx->sram_wr, memory_order_acquire);
        uint32_t avail = s_wr - s_rd;
        if (avail == 0) continue;

        uint32_t p_wr = atomic_load_explicit(&ctx->psram_wr, memory_order_relaxed);
        uint32_t p_rd = atomic_load_explicit(&ctx->psram_rd, memory_order_acquire);
        uint32_t p_used = p_wr - p_rd;
        uint32_t p_free = ctx->psram_cap - p_used;

        const uint32_t to_copy = gaps_transfer(&ctx->sram_gaps, s_rd, avail, &ctx->psram_gaps, p_wr, p_free, &pending);
        if (avail > to_copy) {
            uint32_t d = avail - to_copy;
            atomic_fetch_add_explicit(&ctx->drop_psram, d, memory_order_relaxed);
        }

        uint32_t copied = 0;
        while (copied < to_copy) {
            uint32_t s_off = (s_rd + copied) & SRAM_RING_MASK;
            uint32_t p_off = (p_wr + copied) & ctx->psram_mask;
            uint32_t n = to_copy - copied;
            if (n > SRAM_RING_CAP - s_off)   n = SRAM_RING_CAP - s_off;
            if (n > ctx->psram_cap - p_off)  n = ctx->psram_cap - p_off;
            memcpy(&ctx->psram_ring[p_off], &ctx->sram_ring[s_off], n * sizeof(sigcap_sample_pair_t));
            copied += n;
        }

        if (p_used + to_copy > ctx->psram_peak) {
            ctx->psram_peak = p_used + to_copy;
        }

        atomic_store_explicit(&ctx->psram_wr, p_wr + to_copy, memory_order_release);
        atomic_store_explicit(&ctx->sram_rd, s_rd + avail, memory_order_release);
    }

    xSemaphoreGive(ctx->c0_done_sem);
    vTaskDelete(NULL);
}

static void free_stream_ctx(sigcap_stream_ctx_t *ctx)
{
    if (!ctx) return;
    free(ctx->sram_gaps.entries);
    free(ctx->psram_gaps.entries);
    if (ctx->sram_ring)   free(ctx->sram_ring);
    if (ctx->ready_sem)   vSemaphoreDelete(ctx->ready_sem);
    if (ctx->c1_done_sem) vSemaphoreDelete(ctx->c1_done_sem);
    if (ctx->c0_done_sem) vSemaphoreDelete(ctx->c0_done_sem);
    free(ctx);
}

/* A done signal is each worker's final access to ctx. No timed-out join may fall through to free. */
static void stop_workers(sigcap_stream_ctx_t *ctx, bool drain_started)
{
    atomic_store_explicit(&ctx->stop_req, true, memory_order_release);
    const bool sampler_done = xSemaphoreTake(ctx->c1_done_sem, pdMS_TO_TICKS(2000)) == pdTRUE;
    const bool drain_done = drain_started && xSemaphoreTake(ctx->c0_done_sem, pdMS_TO_TICKS(2000)) == pdTRUE;
    if (!stream_can_release(sampler_done, drain_started, drain_done))
    {
        restart_stream_fault(sampler_done ? "drain shutdown" : "sampler shutdown");
    }
}

static esp_err_t start_failed(sigcap_stream_ctx_t *ctx, const char *stage, esp_err_t err)
{
    report_failure(stage, err);
    free_stream_ctx(ctx);
    return err;
}

esp_err_t sigcap_stream_start(ads8681w_t *adc_i,
                              ads8681w_t *adc_v,
                              uint32_t rate_hz,
                              uint32_t sclk_hz,
                              uint32_t osr,
                              sigcap_stream_ctx_t **out_ctx,
                              uint32_t *out_eff_hz,
                              uint32_t *out_eff_osr)
{
    if (!adc_i || !adc_v || !out_ctx) return ESP_ERR_INVALID_ARG;
    if (rate_hz < 500u)               rate_hz = 500u;
    if (rate_hz > STREAM_MAX_RATE_HZ) rate_hz = STREAM_MAX_RATE_HZ;
    if (sclk_hz < 1000000u || sclk_hz > 26666667u) sclk_hz = 26666667u;

    const uint32_t mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    const uint64_t cpu_hz = (uint64_t)mhz * 1000000ull;
    uint32_t period_cycles = (uint32_t)((cpu_hz + (rate_hz / 2u)) / rate_hz);
    uint32_t min_cycles = (uint32_t)((cpu_hz + (STREAM_MAX_RATE_HZ / 2u)) / STREAM_MAX_RATE_HZ);
    if (period_cycles < min_cycles) period_cycles = min_cycles;
    uint32_t eff_hz = (uint32_t)((cpu_hz + (period_cycles / 2u)) / period_cycles);

    /*
     * Compute maximum safe OSR for the dedicated Core-1 IRAM poll loop (~2.45 us/sub-sample).
     * Reserve >= 2.0 us (or ~8% of period, capped at 20 us) for SysTick / bus margin.
     */
    const uint32_t period_100ns = (uint32_t)(((uint64_t)period_cycles * 10ull + (mhz / 2u)) / mhz);
    uint32_t margin_100ns = period_100ns / 12u; /* ~8% */
    if (margin_100ns < 20u)  margin_100ns = 20u;  /* >= 2.0 us */
    if (margin_100ns > 200u) margin_100ns = 200u; /* <= 20 us */
    uint32_t max_osr = 1u;
    if (period_100ns > margin_100ns + 25u) {
        max_osr = (period_100ns - margin_100ns) / 25u;
        if (max_osr < 1u)  max_osr = 1u;
        if (max_osr > 64u) max_osr = 64u;
    }

    uint32_t eff_osr = (osr == 0u) ? max_osr : osr;
    if (eff_osr < 1u)       eff_osr = 1u;
    if (eff_osr > max_osr)  eff_osr = max_osr;

    size_t raw_cap = 0;
    sigcap_sample_pair_t *psram_buf = sigcap_capture_get_raw_buf(&raw_cap);
    if (!psram_buf || raw_cap < 4096u) {
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t psram_cap = 4096u;
    while ((psram_cap << 1) <= raw_cap) {
        psram_cap <<= 1;
    }

    sigcap_stream_ctx_t *ctx = heap_caps_calloc(1, sizeof(*ctx), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!ctx)
    {
        return start_failed(NULL, "context", ESP_ERR_NO_MEM);
    }

    ctx->sram_ring   = heap_caps_malloc(SRAM_RING_CAP * sizeof(sigcap_sample_pair_t),
                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    gaps_init(&ctx->sram_gaps, heap_caps_malloc(SRAM_GAPS * sizeof(sigcap_gap_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), SRAM_GAPS);
    gaps_init(&ctx->psram_gaps, heap_caps_malloc(PSRAM_GAPS * sizeof(sigcap_gap_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT), PSRAM_GAPS);
    ctx->ready_sem   = xSemaphoreCreateBinary();
    ctx->c1_done_sem = xSemaphoreCreateBinary();
    ctx->c0_done_sem = xSemaphoreCreateBinary();
    if (!ctx->sram_gaps.entries || !ctx->psram_gaps.entries || !ctx->sram_ring || !ctx->ready_sem || !ctx->c1_done_sem ||
        !ctx->c0_done_sem)
    {
        const char *stage = "semaphore";
        if (!ctx->sram_ring)
        {
            stage = "internal ring";
        }
        else if (!ctx->sram_gaps.entries || !ctx->psram_gaps.entries)
        {
            stage = "gap buffers";
        }
        return start_failed(ctx, stage, ESP_ERR_NO_MEM);
    }

    ctx->adc_i              = adc_i;
    ctx->adc_v              = adc_v;
    ctx->hw_i               = host_to_hw(adc_i->cfg.spi_host);
    ctx->hw_v               = host_to_hw(adc_v->cfg.spi_host);
    ctx->cs_mask            = (1u << adc_i->cfg.gpio_cs) | (1u << adc_v->cfg.gpio_cs);
    ctx->rvs_mask           = (1u << adc_i->cfg.gpio_rvs) | (1u << adc_v->cfg.gpio_rvs);
    ctx->rvs_timeout_cycles = mhz * 10u; /* 10 us */
    ctx->acq_min_cycles     = (uint32_t)((350ull * mhz + 999ull) / 1000ull);
    ctx->period_ticks_10mhz = period_100ns;
    ctx->period_cycles      = period_cycles;
    ctx->max_ok_cycles      = period_cycles * 2u;
    ctx->eff_rate_hz        = eff_hz;
    ctx->osr                = eff_osr;
    /* Uniformly distribute sub-samples across (period - margin) for clean sinc anti-aliasing */
    if (eff_osr > 1u && period_100ns > 100u) {
        uint32_t span_100ns = (period_100ns > margin_100ns + 25u) ? (period_100ns - margin_100ns - 25u) : 0u;
        uint32_t step_100ns = span_100ns / (eff_osr - 1u);
        ctx->sub_period_cycles = (uint32_t)(((uint64_t)step_100ns * mhz) / 10ull);
    } else {
        ctx->sub_period_cycles = 0u;
    }
    ctx->sclk_hz            = (int)sclk_hz;
    ctx->psram_ring         = psram_buf;
    ctx->psram_cap          = psram_cap;
    ctx->psram_mask         = psram_cap - 1u;
    ctx->last_read_us       = esp_timer_get_time();

    atomic_init(&ctx->sram_wr, 0u);
    atomic_init(&ctx->sram_rd, 0u);
    atomic_init(&ctx->psram_wr, 0u);
    atomic_init(&ctx->psram_rd, 0u);
    atomic_init(&ctx->drop_late, 0u);
    atomic_init(&ctx->drop_rvs, 0u);
    atomic_init(&ctx->drop_sram, 0u);
    atomic_init(&ctx->drop_psram, 0u);
    atomic_init(&ctx->stop_req, false);
    atomic_init(&ctx->failed, false);

    BaseType_t ok1 = xTaskCreatePinnedToCore(stream_core1_task, "stream_c1", 4096, ctx,
                                             configMAX_PRIORITIES - 3, &ctx->c1_task, 1);
    if (ok1 != pdPASS)
    {
        return start_failed(ctx, "sampler task", ESP_ERR_NO_MEM);
    }

    if (xSemaphoreTake(ctx->ready_sem, pdMS_TO_TICKS(2000)) != pdTRUE)
    {
        stop_workers(ctx, false);
        return start_failed(ctx, "sampler ready", ESP_ERR_TIMEOUT);
    }
    if (ctx->init_err != ESP_OK)
    {
        stop_workers(ctx, false);
        return start_failed(ctx, "ADC setup", ctx->init_err);
    }

    BaseType_t ok0 = xTaskCreatePinnedToCore(stream_core0_drain_task, "stream_c0_drain", 3072, ctx,
                                             configMAX_PRIORITIES - 4, &ctx->c0_drain_task, 0);
    if (ok0 != pdPASS)
    {
        stop_workers(ctx, false);
        return start_failed(ctx, "drain task", ESP_ERR_NO_MEM);
    }

    ESP_LOGI(TAG, "Core-1 IRAM-poll stream started: %u Hz (osr=%ux, cyc=%u@%uMHz, SRAM=%u + PSRAM=%u pairs)",
             (unsigned)eff_hz, (unsigned)eff_osr, (unsigned)period_cycles, (unsigned)mhz, (unsigned)SRAM_RING_CAP, (unsigned)psram_cap);
    sigcap_telemetry_begin(eff_hz);
    *out_ctx = ctx;
    if (out_eff_hz) *out_eff_hz = eff_hz;
    if (out_eff_osr) *out_eff_osr = eff_osr;
    return ESP_OK;
}

uint32_t sigcap_stream_read(sigcap_stream_ctx_t *ctx,
                            sigcap_sample_pair_t *dst,
                            uint32_t want_pairs,
                            uint32_t timeout_ms,
                            uint32_t *out_dropped,
                            uint32_t *out_achieved_hz)
{
    if (!ctx || !dst || want_pairs == 0) return 0;

    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
    uint32_t rd = atomic_load_explicit(&ctx->psram_rd, memory_order_relaxed);

    while (true) {
        uint32_t wr = atomic_load_explicit(&ctx->psram_wr, memory_order_acquire);
        uint32_t avail = wr - rd;
        if (avail >= want_pairs) {
            uint32_t delta_drops = 0;
            want_pairs = gaps_span(&ctx->psram_gaps, rd, want_pairs, &delta_drops);
            uint32_t idx = rd & ctx->psram_mask;
            uint32_t first = ctx->psram_cap - idx;
            if (first >= want_pairs) {
                memcpy(dst, &ctx->psram_ring[idx], want_pairs * sizeof(sigcap_sample_pair_t));
            } else {
                memcpy(dst, &ctx->psram_ring[idx], first * sizeof(sigcap_sample_pair_t));
                memcpy(dst + first, &ctx->psram_ring[0], (want_pairs - first) * sizeof(sigcap_sample_pair_t));
            }
            atomic_store_explicit(&ctx->psram_rd, rd + want_pairs, memory_order_release);

            sigcap_telemetry_feed(dst, want_pairs, delta_drops, avail > ctx->psram_cap / 2);
            if (out_dropped) {
                *out_dropped = delta_drops;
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
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void sigcap_stream_stop(sigcap_stream_ctx_t *ctx)
{
    if (!ctx) return;
    stop_workers(ctx, true);

    const uint32_t mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    s_last_stats.valid            = true;
    s_last_stats.eff_rate_hz      = ctx->eff_rate_hz;
    s_last_stats.eff_osr          = ctx->osr;
    s_last_stats.samples_produced = ctx->samples_produced;
    s_last_stats.drop_late        = atomic_load_explicit(&ctx->drop_late, memory_order_relaxed);
    s_last_stats.drop_rvs         = atomic_load_explicit(&ctx->drop_rvs, memory_order_relaxed);
    s_last_stats.drop_sram        = atomic_load_explicit(&ctx->drop_sram, memory_order_relaxed);
    s_last_stats.drop_psram       = atomic_load_explicit(&ctx->drop_psram, memory_order_relaxed);
    s_last_stats.max_isr_ns       = (uint32_t)(((uint64_t)ctx->max_isr_cyc * 1000ull) / mhz);
    s_last_stats.max_dt_ns        = (uint32_t)(((uint64_t)ctx->max_dt_cyc * 1000ull) / mhz);
    s_last_stats.sram_peak        = ctx->sram_peak;
    s_last_stats.psram_peak       = ctx->psram_peak;

    ESP_LOGI(TAG, "Core-1 stream stopped: rate=%u Hz n=%u drops=(late=%u rvs=%u sram=%u psram=%u) max_isr=%u ns max_dt=%u ns sram_pk=%u psram_pk=%u",
             (unsigned)s_last_stats.eff_rate_hz,
             (unsigned)s_last_stats.samples_produced,
             (unsigned)s_last_stats.drop_late,
             (unsigned)s_last_stats.drop_rvs,
             (unsigned)s_last_stats.drop_sram,
             (unsigned)s_last_stats.drop_psram,
             (unsigned)s_last_stats.max_isr_ns,
             (unsigned)s_last_stats.max_dt_ns,
             (unsigned)s_last_stats.sram_peak,
             (unsigned)s_last_stats.psram_peak);

    sigcap_telemetry_end();
    free_stream_ctx(ctx);
}

void sigcap_stream_get_last_stats(sigcap_stream_stats_t *out)
{
    if (!out) return;
    *out = s_last_stats;
}
