#include "sigcap_ota.h"
#include "sigcap_state.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static SemaphoreHandle_t s_mutex = NULL;
static ads8681w_t   *s_adc_i = NULL;
static ads8681w_t   *s_adc_v = NULL;
static sigcap_cal_t *s_cal   = NULL;

static sigcap_capture_result_t s_last_res;
static uint32_t s_capture_id = 0;
static bool s_has_last = false;

esp_err_t sigcap_state_init(ads8681w_t *adc_i, ads8681w_t *adc_v, sigcap_cal_t *cal)
{
    if (!adc_i || !adc_v || !cal) return ESP_ERR_INVALID_ARG;
    s_adc_i = adc_i;
    s_adc_v = adc_v;
    s_cal   = cal;
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateRecursiveMutex();
        if (!s_mutex) return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool sigcap_state_lock(uint32_t timeout_ms)
{
    if (!s_mutex || sigcap_ota_pending()) return false;
    return xSemaphoreTakeRecursive(s_mutex, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void sigcap_state_unlock(void)
{
    if (s_mutex) {
        xSemaphoreGiveRecursive(s_mutex);
    }
}

ads8681w_t   *sigcap_state_adc_i(void) { return s_adc_i; }
ads8681w_t   *sigcap_state_adc_v(void) { return s_adc_v; }
sigcap_cal_t *sigcap_state_cal(void)   { return s_cal;   }

typedef struct {
    sigcap_capture_mode_t mode;
    uint32_t count;
    uint32_t rate_hz;
    uint32_t sclk_hz;
    sigcap_capture_result_t *res;
    esp_err_t err;
    SemaphoreHandle_t done;
} cap_job_t;

static void core1_capture_task(void *arg)
{
    cap_job_t *job = (cap_job_t *)arg;
    job->err = sigcap_capture_run(s_adc_i, s_adc_v, s_cal,
                                  job->mode, job->count, job->rate_hz, job->sclk_hz, job->res);
    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}

esp_err_t sigcap_state_capture(sigcap_capture_mode_t mode,
                               uint32_t count,
                               uint32_t rate_hz,
                               uint32_t sclk_hz,
                               sigcap_capture_result_t *out_res,
                               uint32_t *out_capture_id)
{
    if (!sigcap_state_lock(15000)) {
        return ESP_ERR_TIMEOUT;
    }

    sigcap_capture_result_t tmp;
    esp_err_t err = ESP_OK;

    /* Run high-speed hardware SPI captures pinned to Core 1 to isolate from Core 0 Wi-Fi/USB */
    if (mode != SIGCAP_CAP_MODE_BITBANG_1SDO && xPortGetCoreID() != 1) {
        cap_job_t job = {
            .mode = mode,
            .count = count,
            .rate_hz = rate_hz,
            .sclk_hz = sclk_hz,
            .res = &tmp,
            .err = ESP_FAIL,
            .done = xSemaphoreCreateBinary(),
        };
        if (job.done && xTaskCreatePinnedToCore(core1_capture_task, "cap_c1", 4096, &job,
                                                configMAX_PRIORITIES - 3, NULL, 1) == pdPASS) {
            xSemaphoreTake(job.done, portMAX_DELAY);
            err = job.err;
        } else {
            err = sigcap_capture_run(s_adc_i, s_adc_v, s_cal, mode, count, rate_hz, sclk_hz, &tmp);
        }
        if (job.done) {
            vSemaphoreDelete(job.done);
        }
    } else {
        err = sigcap_capture_run(s_adc_i, s_adc_v, s_cal, mode, count, rate_hz, sclk_hz, &tmp);
    }

    if (err == ESP_OK) {
        s_last_res = tmp;
        s_capture_id++;
        s_has_last = true;
        if (out_res) *out_res = tmp;
        if (out_capture_id) *out_capture_id = s_capture_id;
    }

    sigcap_state_unlock();
    return err;
}

bool sigcap_state_get_last_capture(sigcap_capture_result_t *out_res, uint32_t *out_capture_id)
{
    if (!sigcap_state_lock(2000)) return false;
    bool ok = s_has_last;
    if (ok) {
        if (out_res) *out_res = s_last_res;
        if (out_capture_id) *out_capture_id = s_capture_id;
    }
    sigcap_state_unlock();
    return ok;
}

esp_err_t sigcap_state_build_bin_header(sigcap_bin_header_t *hdr,
                                        const sigcap_sample_pair_t **out_pairs,
                                        uint32_t *out_count)
{
    if (!hdr) return ESP_ERR_INVALID_ARG;
    if (!s_has_last) return ESP_ERR_INVALID_STATE;

    uint32_t count = 0;
    const sigcap_sample_pair_t *buf = sigcap_capture_get_buffer(&count);
    if (!buf || count == 0) return ESP_ERR_INVALID_STATE;

    memset(hdr, 0, sizeof(*hdr));
    hdr->magic             = SIGCAP_BIN_MAGIC;
    hdr->header_bytes      = (uint16_t)sizeof(*hdr);
    hdr->format_version    = SIGCAP_BIN_VERSION;
    hdr->sample_count      = count;
    hdr->requested_rate_hz = s_last_res.requested_rate_hz;
    hdr->achieved_rate_hz  = s_last_res.achieved_rate_hz;
    hdr->dropped_samples   = s_last_res.dropped_samples;
    hdr->iv_skew_ns        = s_last_res.iv_skew_ns;
    hdr->i_range_reg       = s_last_res.i_range_reg;
    hdr->v_range_reg       = s_last_res.v_range_reg;
    hdr->capture_mode      = (uint8_t)s_last_res.mode;
    hdr->flags             = s_cal->valid ? 1u : 0u;
    hdr->cal_version       = s_cal->version;
    hdr->i_zero_code       = (float)s_cal->i_zero_code;
    hdr->i_v_per_a         = (float)s_cal->i_v_per_a;
    hdr->i_polarity        = (float)s_cal->i_polarity;
    hdr->v_zero_code       = (float)s_cal->v_zero_code;
    hdr->v_v_per_v         = (float)s_cal->v_v_per_v;
    hdr->v_polarity        = (float)s_cal->v_polarity;
    hdr->payload_crc32     = sigcap_crc32(0u, buf, (size_t)count * sizeof(sigcap_sample_pair_t));
    hdr->header_crc32      = sigcap_crc32(0u, hdr, sizeof(*hdr) - sizeof(hdr->header_crc32));

    if (out_pairs) *out_pairs = buf;
    if (out_count) *out_count = count;
    return ESP_OK;
}
