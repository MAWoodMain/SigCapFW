#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start HTTP REST + binary capture server on port 80 with CORS and
 *        Chrome Local Network Access (Access-Control-Allow-Private-Network: true).
 */
esp_err_t sigcap_http_start(void);

/**
 * @brief Stop HTTP server if running.
 */
esp_err_t sigcap_http_stop(void);

bool sigcap_http_is_running(void);

#ifdef __cplusplus
}
#endif
