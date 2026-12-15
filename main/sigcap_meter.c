#include "sigcap_meter.h"
#include <math.h>

void sigcap_meter_add(sigcap_meter_t *m, const sigcap_sample_pair_t *pairs,
                      uint32_t count, int v_zero)
{
    // Centre first so even the rail-to-rail products fit signed 32 bits.
    for (uint32_t j = 0; j < count; ++j) {
        int32_t i = (int)pairs[j].current_code - 32768;
        int32_t v = (int)pairs[j].voltage_code - 32768;
        m->i += i;
        m->v += v;
        m->ii += i * i;
        m->vv += v * v;
        m->iv += i * v;
        // Hysteresis rejects noise near the voltage zero crossing.
        if (pairs[j].voltage_code < v_zero - 128) m->armed = true;
        if (m->armed && pairs[j].voltage_code > v_zero + 128) {
            m->armed = false;
            m->last = m->count + j;
            if (!m->crossings++) m->first = m->last;
        }
    }
    m->count += count;
}

sigcap_reading_t sigcap_meter_read(const sigcap_meter_t *m, double rate,
                                  double iz, double vz, double i_scale, double v_scale)
{
    sigcap_reading_t r = {0};
    if (!m->count) return r;
    double n = m->count;
    double i = m->i / n, v = m->v / n;
    iz -= 32768;
    vz -= 32768;
    r.i_dc = (i - iz) * i_scale;
    r.v_dc = (v - vz) * v_scale;
    r.irms = sqrt(fmax(0, m->ii / n - 2 * iz * i + iz * iz)) * fabs(i_scale);
    r.vrms = sqrt(fmax(0, m->vv / n - 2 * vz * v + vz * vz)) * fabs(v_scale);
    r.watts = (m->iv / n - iz * v - vz * i + iz * vz) * i_scale * v_scale;
    r.va = r.irms * r.vrms;
    if (r.va > 0) r.pf = fmax(-1, fmin(1, r.watts / r.va));
    // Reject noise crossings with the mains input disconnected.
    double ac_v_squared = fmax(0, m->vv / n - v * v) * v_scale * v_scale;
    if (ac_v_squared >= 5.0 * 5.0 && m->crossings > 1) {
        r.hz = rate * (m->crossings - 1) / (m->last - m->first);
    }
    return r;
}
