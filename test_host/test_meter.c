#include "sigcap_meter.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

int main(void)
{
    sigcap_sample_pair_t p[400];
    sigcap_meter_t m = {0};
    for (int j = 0; j < 400; j++) {
        int sign = j % 80 < 40 ? -1 : 1;
        p[j] = (sigcap_sample_pair_t){32770 + sign * 10, 32760 + sign * 200};
    }
    sigcap_meter_add(&m, p, 41, 32760);
    sigcap_meter_add(&m, p + 41, 359, 32760);
    sigcap_reading_t r = sigcap_meter_read(&m, 4000, 32770, 32760, -0.5, 1);
    assert(r.irms == 5 && r.vrms == 200 && r.watts == -1000);
    assert(r.va == 1000 && r.pf == -1 && r.hz == 50 && r.v_dc == 0);
    r = sigcap_meter_read(&m, 4000, 32770, 32760, -0.5, 0.01);
    assert(r.vrms == 2 && r.hz == 0);
    m = (sigcap_meter_t){0};
    p[0] = (sigcap_sample_pair_t){0, 65535};
    for (int j = 0; j < 320000; ++j) sigcap_meter_add(&m, p, 1, 32768);
    r = sigcap_meter_read(&m, 320000, 32768, 32768, 1, 1);
    assert(r.irms == 32768 && r.vrms == 32767 && r.watts == -32768.0 * 32767);
    assert(r.hz == 0);
    m = (sigcap_meter_t){0};
    sigcap_meter_add(&m, p, 1, 32768);
    r = sigcap_meter_read(&m, 4000, 0, 65535, 1, 1);
    assert(r.va == 0 && r.pf == 0 && isfinite(r.pf));
    // A load active for only 10% of a window contributes just its on-time.
    m = (sigcap_meter_t){0};
    for (int j = 0; j < 400; ++j) {
        p[j] = (sigcap_sample_pair_t){32768 + (j < 40 ? 10 : 0), 32868};
    }
    sigcap_meter_add(&m, p, 400, 32768);
    r = sigcap_meter_read(&m, 400, 32768, 32768, 1, 1);
    assert(r.watts == 100 && r.irms == sqrt(10) && r.i_dc == 1);
    puts("Meter tests passed");
}
