/**
 * @file sigcap_ota.h
 * @brief USB pairing and authenticated application updates for SigCap REV A.
 * @date 2026-12-24
 * @version 1.0
 */
#pragma once

#include "esp_http_server.h"

#include <stdbool.h>

/** @brief Start the trial boot deadline before hardware initialisation. */
void sigcap_ota_boot(void);

/** @brief Return true while the new application needs remote confirmation. */
bool sigcap_ota_pending(void);

/** @brief Change the device-specific update credential over the physical console.
 * @param action Either pair or disable.
 * @return Zero on success.
 */
int sigcap_ota_console(const char *action);

/** @brief Return a signed challenge and running image identity.
 * @param req HTTP request.
 * @return HTTP server result.
 */
esp_err_t sigcap_ota_status(httpd_req_t *req);

/** @brief Authorise and stage one application in the inactive partition.
 * @param req HTTP request.
 * @return HTTP server result.
 */
esp_err_t sigcap_ota_upload(httpd_req_t *req);

/** @brief Commit a healthy trial after the controller verifies the new image.
 * @param req HTTP request.
 * @return HTTP server result.
 */
esp_err_t sigcap_ota_confirm(httpd_req_t *req);
