#pragma once

#include "esp_err.h"
#include "ads8681w.h"
#include "sigcap_cal.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the interactive USB Serial/JTAG REPL (esp_console).
 */
esp_err_t sigcap_cli_start(ads8681w_t *adc_i, ads8681w_t *adc_v, sigcap_cal_t *cal);

#ifdef __cplusplus
}
#endif
