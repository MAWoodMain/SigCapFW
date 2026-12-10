#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SIGCAP_CAL_VERSION 1u

typedef struct {
    uint16_t version;
    bool     valid;
    double   i_zero_code;   /* Nominal 32768.0 */
    double   i_v_per_a;     /* Nominal 0.04083333333333333 V/A */
    double   i_polarity;    /* +1.0 or -1.0 */
    double   v_zero_code;   /* Nominal 32768.0 */
    double   v_v_per_v;     /* Nominal 2.0 / 481.0 V/V */
    double   v_polarity;    /* +1.0 or -1.0 */
} sigcap_cal_t;

void sigcap_cal_set_nominal(sigcap_cal_t *cal);
esp_err_t sigcap_cal_load(sigcap_cal_t *cal);
esp_err_t sigcap_cal_save(const sigcap_cal_t *cal);
esp_err_t sigcap_cal_erase(void);
void sigcap_cal_print(const sigcap_cal_t *cal);

#ifdef __cplusplus
}
#endif
