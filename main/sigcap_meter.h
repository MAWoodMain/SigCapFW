#pragma once

#include "ads8681w_proto.h"

typedef struct {
    int64_t i, v, ii, vv, iv;
    uint32_t count, first, last, crossings;
    bool armed;
} sigcap_meter_t;

typedef struct {
    double irms, vrms, watts, va, pf, hz, i_dc, v_dc;
} sigcap_reading_t;

void sigcap_meter_add(sigcap_meter_t *m, const sigcap_sample_pair_t *pairs,
                      uint32_t count, int v_zero);
sigcap_reading_t sigcap_meter_read(const sigcap_meter_t *m, double rate,
                                  double iz, double vz, double i_scale, double v_scale);
