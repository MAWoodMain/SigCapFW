#pragma once

#include "ads8681w_proto.h"
#include "esp_err.h"

#define SIGCAP_TELEMETRY_PORT 49321

esp_err_t sigcap_telemetry_init(void);
esp_err_t sigcap_telemetry_set(bool enabled);
bool sigcap_telemetry_enabled(void);

// Stream owner holds the ADC lock. No sockets or allocations on this path.
void sigcap_telemetry_begin(uint32_t rate);
void sigcap_telemetry_feed(const sigcap_sample_pair_t *pairs, uint32_t count,
                           uint32_t drops, bool pressure);
void sigcap_telemetry_end(void);
