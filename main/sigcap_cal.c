#include "sigcap_cal.h"
#include "sigcap_board.h"

#include <stdio.h>
#include <string.h>
#include "nvs.h"
#include "nvs_flash.h"

#define CAL_NVS_NS  "sigcap_cal"
#define CAL_NVS_KEY "blob_v1"

void sigcap_cal_set_nominal(sigcap_cal_t *cal)
{
    if (!cal) return;
    cal->version     = SIGCAP_CAL_VERSION;
    cal->valid       = false;
    cal->i_zero_code = (double)SIGCAP_ADC_ZERO_CODE;
    cal->i_v_per_a   = SIGCAP_I_NOMINAL_V_PER_A;
    cal->i_polarity  = 1.0;
    cal->v_zero_code = (double)SIGCAP_ADC_ZERO_CODE;
    cal->v_v_per_v   = SIGCAP_V_NOMINAL_V_PER_V;
    cal->v_polarity  = 1.0;
}

esp_err_t sigcap_cal_load(sigcap_cal_t *cal)
{
    if (!cal) return ESP_ERR_INVALID_ARG;
    sigcap_cal_set_nominal(cal);

    nvs_handle_t h;
    esp_err_t err = nvs_open(CAL_NVS_NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK; /* Nominal defaults */
    }
    if (err != ESP_OK) {
        return err;
    }

    sigcap_cal_t stored;
    size_t sz = sizeof(stored);
    err = nvs_get_blob(h, CAL_NVS_KEY, &stored, &sz);
    nvs_close(h);

    if (err == ESP_OK && sz == sizeof(stored) && stored.version == SIGCAP_CAL_VERSION) {
        *cal = stored;
        return ESP_OK;
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    return err;
}

esp_err_t sigcap_cal_save(const sigcap_cal_t *cal)
{
    if (!cal) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(CAL_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    err = nvs_set_blob(h, CAL_NVS_KEY, cal, sizeof(*cal));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t sigcap_cal_erase(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(CAL_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

void sigcap_cal_print(const sigcap_cal_t *cal)
{
    if (!cal) return;
    printf("Calibration (version=%u, status=%s):\n",
           cal->version, cal->valid ? "CALIBRATED (NVS)" : "NOMINAL DEFAULTS");
    printf("  Current (U7): zero=%.2f counts, scale=%.9f V/A (%.4f mV/A), polarity=%+.0f\n",
           cal->i_zero_code, cal->i_v_per_a, cal->i_v_per_a * 1000.0, cal->i_polarity);
    printf("  Voltage (U8): zero=%.2f counts, scale=%.9f V/V (%.4f mV/V), polarity=%+.0f\n",
           cal->v_zero_code, cal->v_v_per_v, cal->v_v_per_v * 1000.0, cal->v_polarity);
}
