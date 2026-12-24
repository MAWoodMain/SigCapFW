#include "sigcap_ota.h"
#include "sigcap_telemetry.h"
#include "sigcap_http.h"
#include "sigcap_board.h"
#include "sigcap_cal.h"
#include "sigcap_capture.h"
#include "sigcap_stream.h"
#include "sigcap_json.h"
#include "sigcap_selftest.h"
#include "sigcap_state.h"
#include "sigcap_wifi.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

static const char *TAG = "sigcap_http";
static httpd_handle_t s_httpd = NULL;
static esp_timer_handle_t s_reboot_timer = NULL;

/* Attach CORS + Chrome Local Network Access (PNA/LNA) headers to EVERY response */
static void set_cors_headers(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type, Accept, X-Requested-With");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Private-Network", "true");
    httpd_resp_set_hdr(req, "Access-Control-Max-Age", "86400");
    httpd_resp_set_hdr(req, "Access-Control-Expose-Headers",
                       "X-SigCap-Capture-Id, X-SigCap-Header-Bytes, X-SigCap-Sample-Count, "
                       "X-SigCap-Achieved-Hz, X-SigCap-Payload-CRC32, X-SigCap-OSR");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

static esp_err_t send_json_resp(httpd_req_t *req, const char *status, cJSON *obj)
{
    set_cors_headers(req);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");

    char *body = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!body) {
        return httpd_resp_send(req, "{\"ok\":false,\"error\":\"oom\"}\n", HTTPD_RESP_USE_STRLEN);
    }
    esp_err_t err = httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
    free(body);
    return err;
}

static cJSON *read_json_body(httpd_req_t *req)
{
    int total = req->content_len;
    if (total <= 0) {
        return cJSON_CreateObject();
    }
    if (total > 2048) {
        return NULL;
    }
    char *buf = malloc((size_t)total + 1u);
    if (!buf) return NULL;

    int received = 0;
    while (received < total) {
        int r = httpd_req_recv(req, buf + received, total - received);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
            free(buf);
            return NULL;
        }
        received += r;
    }
    buf[received] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    return root;
}

/* Wildcard OPTIONS handler for CORS + Local Network Access preflights from HTTPS (GitHub Pages) */
static esp_err_t handle_options(httpd_req_t *req)
{
    set_cors_headers(req);
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t handle_root(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddStringToObject(root, "device", SIGCAP_BOARD_NAME);
    cJSON_AddStringToObject(root, "rev", SIGCAP_BOARD_REV);
    cJSON_AddStringToObject(root, "fw_version", SIGCAP_FW_VERSION);
    cJSON *eps = cJSON_AddArrayToObject(root, "endpoints");
    const char *list[] = {
        "GET /api/status", "GET /api/telemetry", "POST /api/telemetry",
        "GET /api/wifi",
        "GET /api/wifi/scan",
        "POST /api/wifi",
        "DELETE /api/wifi",
        "GET /api/adc/regs",
        "GET /api/adc/read?n=5",
        "POST /api/adc/config",
        "POST /api/adc/testpat",
        "GET /api/cal",
        "POST /api/cal",
        "POST /api/capture",
        "GET /api/capture/stream?count=512&rate_hz=20000&mode=ll",
        "GET /api/stream/continuous?rate_hz=5000&chunk=200",
        "GET /api/capture/last",
        "GET /api/capture/binary",
        "GET /api/capture/csv",
        "POST /api/selftest",
        "POST /api/reboot",
    };
    for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); ++i) {
        cJSON_AddItemToArray(eps, cJSON_CreateString(list[i]));
    }
    return send_json_resp(req, "200 OK", root);
}

static esp_err_t handle_status(httpd_req_t *req)
{
    return send_json_resp(req, "200 OK", sigcap_json_status());
}

static esp_err_t handle_telemetry(httpd_req_t *req)
{
    if (req->method == HTTP_POST) {
        cJSON *body = read_json_body(req);
        cJSON *on = cJSON_GetObjectItemCaseSensitive(body, "enabled");
        if (!cJSON_IsBool(on)) {
            cJSON_Delete(body);
            return send_json_resp(req, "400 Bad Request", sigcap_json_error("bad_json", "Expected enabled boolean"));
        }
        esp_err_t err = sigcap_telemetry_set(cJSON_IsTrue(on));
        cJSON_Delete(body);
        if (err != ESP_OK) {
            return send_json_resp(req, err == ESP_ERR_TIMEOUT ? "409 Conflict" : "500 Internal Server Error",
                                  sigcap_json_error("telemetry", esp_err_to_name(err)));
        }
    }
    return send_json_resp(req, "200 OK", sigcap_json_telemetry());
}

static esp_err_t handle_wifi_get(httpd_req_t *req)
{
    cJSON *root = sigcap_json_wifi_status();
    cJSON_AddBoolToObject(root, "ok", true);
    return send_json_resp(req, "200 OK", root);
}

static esp_err_t handle_wifi_scan(httpd_req_t *req)
{
    sigcap_wifi_ap_t list[SIGCAP_WIFI_MAX_SCAN_RESULTS];
    size_t count = 0;
    esp_err_t err = sigcap_wifi_scan(list, SIGCAP_WIFI_MAX_SCAN_RESULTS, &count);
    if (err != ESP_OK) {
        return send_json_resp(req, "500 Internal Server Error",
                              sigcap_json_error("scan_failed", esp_err_to_name(err)));
    }
    return send_json_resp(req, "200 OK", sigcap_json_wifi_scan(list, count));
}

static esp_err_t handle_wifi_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_json_resp(req, "400 Bad Request", sigcap_json_error("bad_json", "Invalid JSON body"));
    }

    sigcap_wifi_cfg_t cfg;
    sigcap_wifi_cfg_load(&cfg);

    cJSON *j_ssid = cJSON_GetObjectItem(body, "ssid");
    cJSON *j_pass = cJSON_GetObjectItem(body, "password");
    cJSON *j_host = cJSON_GetObjectItem(body, "hostname");
    cJSON *j_auto = cJSON_GetObjectItem(body, "autoconnect");
    cJSON *j_txp  = cJSON_GetObjectItem(body, "tx_power_dbm");
    cJSON *j_conn = cJSON_GetObjectItem(body, "connect");

    if (cJSON_IsString(j_ssid)) {
        strncpy(cfg.ssid, j_ssid->valuestring, sizeof(cfg.ssid) - 1);
        cfg.ssid[sizeof(cfg.ssid) - 1] = '\0';
    }
    if (cJSON_IsString(j_pass)) {
        strncpy(cfg.password, j_pass->valuestring, sizeof(cfg.password) - 1);
        cfg.password[sizeof(cfg.password) - 1] = '\0';
    }
    if (cJSON_IsString(j_host) && j_host->valuestring[0] != '\0') {
        strncpy(cfg.hostname, j_host->valuestring, sizeof(cfg.hostname) - 1);
        cfg.hostname[sizeof(cfg.hostname) - 1] = '\0';
    }
    if (cJSON_IsBool(j_auto)) {
        cfg.autoconnect = cJSON_IsTrue(j_auto);
    }
    if (cJSON_IsNumber(j_txp)) {
        cfg.tx_power_dbm = (int8_t)j_txp->valueint;
    }

    bool do_connect = cJSON_IsBool(j_conn) ? cJSON_IsTrue(j_conn) : true;
    cJSON_Delete(body);

    esp_err_t err = sigcap_wifi_cfg_save(&cfg);
    if (err != ESP_OK) {
        return send_json_resp(req, "500 Internal Server Error",
                              sigcap_json_error("nvs_save_failed", esp_err_to_name(err)));
    }

    cJSON *resp = sigcap_json_wifi_status();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddBoolToObject(resp, "saved", true);
    cJSON_AddBoolToObject(resp, "reconnecting", do_connect && cfg.ssid[0] != '\0');

    esp_err_t serr = send_json_resp(req, "200 OK", resp);
    if (do_connect && cfg.ssid[0] != '\0') {
        sigcap_wifi_reconnect_async(300);
    }
    return serr;
}

static esp_err_t handle_wifi_delete(httpd_req_t *req)
{
    sigcap_wifi_cfg_clear();
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddBoolToObject(resp, "cleared", true);
    return send_json_resp(req, "200 OK", resp);
}

static esp_err_t handle_adc_regs(httpd_req_t *req)
{
    if (!sigcap_state_lock(5000)) {
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "ADC busy"));
    }
    ads8681w_regs_t ri, rv;
    esp_err_t ei = ads8681w_dump_regs(sigcap_state_adc_i(), &ri);
    esp_err_t ev = ads8681w_dump_regs(sigcap_state_adc_v(), &rv);
    sigcap_state_unlock();

    if (ei != ESP_OK || ev != ESP_OK) {
        return send_json_resp(req, "500 Internal Server Error",
                              sigcap_json_error("adc_read_failed", esp_err_to_name(ei != ESP_OK ? ei : ev)));
    }
    return send_json_resp(req, "200 OK", sigcap_json_adc_regs(&ri, &rv));
}

static esp_err_t handle_adc_read(httpd_req_t *req)
{
    int n = 5;
    char q[64] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char val[16];
        if (httpd_query_key_value(q, "n", val, sizeof(val)) == ESP_OK) {
            int parsed = atoi(val);
            if (parsed >= 1 && parsed <= 64) n = parsed;
        }
    }

    if (!sigcap_state_lock(5000)) {
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "ADC busy"));
    }

    ads8681w_t *ai = sigcap_state_adc_i();
    ads8681w_t *av = sigcap_state_adc_v();
    sigcap_cal_t *cal = sigcap_state_cal();
    const double i_span = ads8681w_range_span_volts((uint8_t)ai->cached_range_reg, SIGCAP_ADC_VREF_V);
    const double v_span = ads8681w_range_span_volts((uint8_t)av->cached_range_reg, SIGCAP_ADC_VREF_V);

    uint16_t dummy = 0;
    ads8681w_bb_read16_single(ai, &dummy, NULL);
    ads8681w_bb_read16_single(av, &dummy, NULL);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON *arr = cJSON_AddArrayToObject(root, "samples");

    esp_err_t err = ESP_OK;
    for (int k = 0; k < n; ++k) {
        uint16_t ci = 0, cv = 0;
        uint32_t ti = 0, tv = 0;
        if ((err = ads8681w_bb_read16_single(ai, &ci, &ti)) != ESP_OK) break;
        if ((err = ads8681w_bb_read16_single(av, &cv, &tv)) != ESP_OK) break;

        cJSON *s = cJSON_CreateObject();
        cJSON_AddNumberToObject(s, "i_code", ci);
        cJSON_AddNumberToObject(s, "v_code", cv);
        cJSON_AddNumberToObject(s, "i_adc_mv",
            ads8681w_code_to_volts(ci, (uint8_t)ai->cached_range_reg, SIGCAP_ADC_VREF_V) * 1000.0);
        cJSON_AddNumberToObject(s, "v_adc_mv",
            ads8681w_code_to_volts(cv, (uint8_t)av->cached_range_reg, SIGCAP_ADC_VREF_V) * 1000.0);
        cJSON_AddNumberToObject(s, "i_amps",
            sigcap_code_to_units(ci, cal->i_zero_code, i_span, cal->i_v_per_a, cal->i_polarity));
        cJSON_AddNumberToObject(s, "v_volts",
            sigcap_code_to_units(cv, cal->v_zero_code, v_span, cal->v_v_per_v, cal->v_polarity));
        cJSON_AddNumberToObject(s, "i_tconv_ns", ti);
        cJSON_AddNumberToObject(s, "v_tconv_ns", tv);
        cJSON_AddItemToArray(arr, s);
    }
    sigcap_state_unlock();

    if (err != ESP_OK) {
        cJSON_Delete(root);
        return send_json_resp(req, "500 Internal Server Error",
                              sigcap_json_error("adc_read_failed", esp_err_to_name(err)));
    }
    return send_json_resp(req, "200 OK", root);
}

static esp_err_t handle_adc_config(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_json_resp(req, "400 Bad Request", sigcap_json_error("bad_json", "Invalid JSON body"));
    }

    if (!sigcap_state_lock(5000)) {
        cJSON_Delete(body);
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "ADC busy"));
    }

    ads8681w_t *ai = sigcap_state_adc_i();
    ads8681w_t *av = sigcap_state_adc_v();
    esp_err_t err = ESP_OK;

    bool clear_alarms = cJSON_IsTrue(cJSON_GetObjectItem(body, "clear_alarms"));
    if (cJSON_IsTrue(cJSON_GetObjectItem(body, "reset_defaults"))) {
        err = ads8681w_configure_defaults(ai);
        if (err == ESP_OK) err = ads8681w_configure_defaults(av);
    } else {
        cJSON *ir = cJSON_GetObjectItem(body, "i_range");
        cJSON *vr = cJSON_GetObjectItem(body, "v_range");
        if (cJSON_IsNumber(ir)) {
            err = ads8681w_set_range(ai, (uint16_t)ir->valueint);
        }
        if (err == ESP_OK && cJSON_IsNumber(vr)) {
            err = ads8681w_set_range(av, (uint16_t)vr->valueint);
        }
        if (err == ESP_OK && clear_alarms) {
            err = ads8681w_clear_alarms(ai, NULL, NULL);
            if (err == ESP_OK) err = ads8681w_clear_alarms(av, NULL, NULL);
        }
    }

    ads8681w_regs_t ri, rv;
    if (err == ESP_OK) {
        err = ads8681w_dump_regs(ai, &ri);
        if (err == ESP_OK) err = ads8681w_dump_regs(av, &rv);
    }
    sigcap_state_unlock();
    cJSON_Delete(body);

    if (err != ESP_OK) {
        return send_json_resp(req, "500 Internal Server Error",
                              sigcap_json_error("adc_config_failed", esp_err_to_name(err)));
    }
    return send_json_resp(req, "200 OK", sigcap_json_adc_regs(&ri, &rv));
}

static esp_err_t handle_adc_testpat(httpd_req_t *req)
{
    if (!sigcap_state_lock(10000)) {
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "ADC busy"));
    }
    bool ok_i = sigcap_selftest_adc_patterns(sigcap_state_adc_i(), false);
    bool ok_v = sigcap_selftest_adc_patterns(sigcap_state_adc_v(), false);
    sigcap_state_unlock();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", ok_i && ok_v);
    cJSON_AddBoolToObject(root, "current_ok", ok_i);
    cJSON_AddBoolToObject(root, "voltage_ok", ok_v);
    return send_json_resp(req, "200 OK", root);
}

static esp_err_t handle_cal_get(httpd_req_t *req)
{
    if (!sigcap_state_lock(2000)) {
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "Busy"));
    }
    cJSON *o = sigcap_json_cal(sigcap_state_cal());
    sigcap_state_unlock();
    cJSON_AddBoolToObject(o, "ok", true);
    return send_json_resp(req, "200 OK", o);
}

static esp_err_t handle_cal_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_json_resp(req, "400 Bad Request", sigcap_json_error("bad_json", "Invalid JSON body"));
    }

    if (!sigcap_state_lock(10000)) {
        cJSON_Delete(body);
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "ADC busy"));
    }

    sigcap_cal_t *cal = sigcap_state_cal();
    cJSON *j_act = cJSON_GetObjectItem(body, "action");
    const char *act = cJSON_IsString(j_act) ? j_act->valuestring : "set";
    esp_err_t err = ESP_OK;

    if (strcmp(act, "reset") == 0) {
        sigcap_cal_erase();
        sigcap_cal_set_nominal(cal);
    } else if (strcmp(act, "zero") == 0) {
        cJSON *j_ch = cJSON_GetObjectItem(body, "channel");
        const char *ch = cJSON_IsString(j_ch) ? j_ch->valuestring : "both";
        sigcap_capture_result_t r;
        err = sigcap_state_capture(SIGCAP_CAP_MODE_BITBANG_1SDO, 1024, 1000, 1000000, &r, NULL);
        if (err == ESP_OK) {
            if (strcmp(ch, "i") == 0 || strcmp(ch, "both") == 0) cal->i_zero_code = r.current.mean_code;
            if (strcmp(ch, "v") == 0 || strcmp(ch, "both") == 0) cal->v_zero_code = r.voltage.mean_code;
            cal->valid = true;
            err = sigcap_cal_save(cal);
        }
    } else if (strcmp(act, "scale") == 0) {
        cJSON *j_ch  = cJSON_GetObjectItem(body, "channel");
        cJSON *j_ref = cJSON_GetObjectItem(body, "ref_rms");
        if (!cJSON_IsString(j_ch) || !cJSON_IsNumber(j_ref) || j_ref->valuedouble <= 0.0) {
            err = ESP_ERR_INVALID_ARG;
        } else {
            sigcap_capture_result_t r;
            err = sigcap_state_capture(SIGCAP_CAP_MODE_SPI_2SDO_LL, 4096, 10000, 20000000, &r, NULL);
            if (err == ESP_OK) {
                if (strcmp(j_ch->valuestring, "i") == 0) {
                    cal->i_v_per_a = (r.current.rms_noise_uv * 1e-6) / j_ref->valuedouble;
                } else if (strcmp(j_ch->valuestring, "v") == 0) {
                    cal->v_v_per_v = (r.voltage.rms_noise_uv * 1e-6) / j_ref->valuedouble;
                } else {
                    err = ESP_ERR_INVALID_ARG;
                }
                if (err == ESP_OK) {
                    cal->valid = true;
                    err = sigcap_cal_save(cal);
                }
            }
        }
    } else {
        /* Explicit manual update */
        cJSON *v;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(body, "i_zero_code"))) cal->i_zero_code = v->valuedouble;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(body, "i_v_per_a")) && v->valuedouble > 0.0) cal->i_v_per_a = v->valuedouble;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(body, "i_polarity"))) cal->i_polarity = (v->valuedouble < 0.0) ? -1.0 : 1.0;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(body, "v_zero_code"))) cal->v_zero_code = v->valuedouble;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(body, "v_v_per_v")) && v->valuedouble > 0.0) cal->v_v_per_v = v->valuedouble;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(body, "v_polarity"))) cal->v_polarity = (v->valuedouble < 0.0) ? -1.0 : 1.0;
        cal->valid = true;
        err = sigcap_cal_save(cal);
    }

    cJSON *resp = (err == ESP_OK) ? sigcap_json_cal(cal) : NULL;
    sigcap_state_unlock();
    cJSON_Delete(body);

    if (err != ESP_OK) {
        return send_json_resp(req, "400 Bad Request", sigcap_json_error("cal_failed", esp_err_to_name(err)));
    }
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json_resp(req, "200 OK", resp);
}

static sigcap_capture_mode_t parse_mode_str(const char *s)
{
    if (!s) return SIGCAP_CAP_MODE_SPI_2SDO_LL;
    if (strcmp(s, "bb") == 0 || strcmp(s, "bitbang-1sdo") == 0) return SIGCAP_CAP_MODE_BITBANG_1SDO;
    if (strcmp(s, "spi1") == 0 || strcmp(s, "spi-1sdo") == 0)   return SIGCAP_CAP_MODE_SPI_1SDO;
    if (strcmp(s, "dio") == 0 || strcmp(s, "spi-2sdo-dio") == 0) return SIGCAP_CAP_MODE_SPI_2SDO_DIO;
    return SIGCAP_CAP_MODE_SPI_2SDO_LL;
}

static esp_err_t handle_capture_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_json_resp(req, "400 Bad Request", sigcap_json_error("bad_json", "Invalid JSON body"));
    }

    uint32_t count = 4096;
    uint32_t rate_hz = 100000;
    uint32_t sclk_hz = 20000000;
    sigcap_capture_mode_t mode = SIGCAP_CAP_MODE_SPI_2SDO_LL;

    cJSON *v;
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(body, "count")))    count   = (uint32_t)v->valuedouble;
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(body, "rate_hz")))  rate_hz = (uint32_t)v->valuedouble;
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(body, "sclk_hz")))  sclk_hz = (uint32_t)v->valuedouble;
    if (cJSON_IsString(v = cJSON_GetObjectItem(body, "mode")))     mode    = parse_mode_str(v->valuestring);
    cJSON_Delete(body);

    if (count == 0 || count > sigcap_capture_max_pairs()) {
        return send_json_resp(req, "400 Bad Request",
                              sigcap_json_error("invalid_count", "count out of range"));
    }

    sigcap_capture_result_t res;
    uint32_t cap_id = 0;
    esp_err_t err = sigcap_state_capture(mode, count, rate_hz, sclk_hz, &res, &cap_id);
    if (err != ESP_OK) {
        return send_json_resp(req, "500 Internal Server Error",
                              sigcap_json_error("capture_failed", esp_err_to_name(err)));
    }
    return send_json_resp(req, "200 OK", sigcap_json_capture_summary(&res, cap_id));
}

static esp_err_t handle_capture_last(httpd_req_t *req)
{
    sigcap_capture_result_t res;
    uint32_t cap_id = 0;
    if (!sigcap_state_get_last_capture(&res, &cap_id)) {
        return send_json_resp(req, "404 Not Found", sigcap_json_error("no_capture", "No capture in buffer yet"));
    }
    return send_json_resp(req, "200 OK", sigcap_json_capture_summary(&res, cap_id));
}

static esp_err_t handle_capture_binary(httpd_req_t *req)
{
    if (!sigcap_state_lock(10000)) {
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "Capture buffer busy"));
    }

    sigcap_bin_header_t hdr;
    const sigcap_sample_pair_t *pairs = NULL;
    uint32_t count = 0;
    esp_err_t err = sigcap_state_build_bin_header(&hdr, &pairs, &count);
    if (err != ESP_OK) {
        sigcap_state_unlock();
        return send_json_resp(req, "404 Not Found", sigcap_json_error("no_capture", "No capture in buffer yet"));
    }

    sigcap_capture_result_t last;
    uint32_t cap_id = 0;
    sigcap_state_get_last_capture(&last, &cap_id);

    char h_id[16], h_hb[16], h_cnt[16], h_hz[16], h_crc[16], h_osr[16];
    snprintf(h_id,  sizeof(h_id),  "%" PRIu32, cap_id);
    snprintf(h_hb,  sizeof(h_hb),  "%u", (unsigned)sizeof(hdr));
    snprintf(h_cnt, sizeof(h_cnt), "%" PRIu32, count);
    snprintf(h_hz,  sizeof(h_hz),  "%" PRIu32, hdr.achieved_rate_hz);
    snprintf(h_crc, sizeof(h_crc), "0x%08" PRIX32, hdr.payload_crc32);
    snprintf(h_osr, sizeof(h_osr), "%" PRIu32, last.eff_osr ? last.eff_osr : 1u);

    set_cors_headers(req);
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "X-SigCap-Capture-Id", h_id);
    httpd_resp_set_hdr(req, "X-SigCap-Header-Bytes", h_hb);
    httpd_resp_set_hdr(req, "X-SigCap-Sample-Count", h_cnt);
    httpd_resp_set_hdr(req, "X-SigCap-Achieved-Hz", h_hz);
    httpd_resp_set_hdr(req, "X-SigCap-Payload-CRC32", h_crc);
    httpd_resp_set_hdr(req, "X-SigCap-OSR", h_osr);

    /* Stream 68-byte LE header followed by raw LE uint16 (I,V) sample pairs in 4 KiB chunks */
    err = httpd_resp_send_chunk(req, (const char *)&hdr, (ssize_t)sizeof(hdr));
    const uint8_t *raw = (const uint8_t *)pairs;
    size_t total = (size_t)count * sizeof(sigcap_sample_pair_t);
    size_t off = 0;
    while (err == ESP_OK && off < total) {
        size_t chunk = total - off;
        if (chunk > 4096u) chunk = 4096u;
        err = httpd_resp_send_chunk(req, (const char *)(raw + off), (ssize_t)chunk);
        off += chunk;
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }

    sigcap_state_unlock();
    return err;
}

/* Single-round-trip low-latency capture + binary stream for rolling views */
static esp_err_t handle_capture_stream(httpd_req_t *req)
{
    uint32_t count   = 512;
    uint32_t rate_hz = 20000;
    uint32_t sclk_hz = 26666667;
    uint32_t osr     = 0;
    sigcap_capture_mode_t mode = SIGCAP_CAP_MODE_SPI_2SDO_LL;

    char q[160] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char val[32];
        if (httpd_query_key_value(q, "count", val, sizeof(val)) == ESP_OK) {
            count = (uint32_t)strtoul(val, NULL, 10);
        }
        if (httpd_query_key_value(q, "rate_hz", val, sizeof(val)) == ESP_OK) {
            rate_hz = (uint32_t)strtoul(val, NULL, 10);
        }
        if (httpd_query_key_value(q, "sclk_hz", val, sizeof(val)) == ESP_OK) {
            sclk_hz = (uint32_t)strtoul(val, NULL, 10);
        }
        if (httpd_query_key_value(q, "mode", val, sizeof(val)) == ESP_OK) {
            mode = parse_mode_str(val);
        }
        if (httpd_query_key_value(q, "osr", val, sizeof(val)) == ESP_OK) {
            osr = (uint32_t)strtoul(val, NULL, 10);
        }
    }

    if (count == 0 || count > sigcap_capture_max_pairs()) {
        return send_json_resp(req, "400 Bad Request",
                              sigcap_json_error("invalid_count", "count out of range"));
    }

    sigcap_capture_set_osr(osr);
    sigcap_capture_result_t res;
    uint32_t cap_id = 0;
    esp_err_t err = sigcap_state_capture(mode, count, rate_hz, sclk_hz, &res, &cap_id);
    if (err != ESP_OK) {
        return send_json_resp(req, "500 Internal Server Error",
                              sigcap_json_error("capture_failed", esp_err_to_name(err)));
    }

    return handle_capture_binary(req);
}

/* Gapless Core-1 ring-buffered continuous binary stream (68-byte prologue + repeated 16-byte SCHK chunks) */
static esp_err_t handle_stream_continuous(httpd_req_t *req)
{
    uint32_t rate_hz = 20000;
    bool exact_gaps = false;
    uint32_t chunk   = 1000;
    uint32_t sclk_hz = 26666667;
    uint32_t osr     = 0; /* 0 = auto maximum safe oversampling */

    char q[160] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char val[32];
        exact_gaps = httpd_query_key_value(q, "gap_format", val, sizeof(val)) == ESP_OK && strcmp(val, "3") == 0;
        if (httpd_query_key_value(q, "rate_hz", val, sizeof(val)) == ESP_OK) {
            rate_hz = (uint32_t)strtoul(val, NULL, 10);
        }
        if (httpd_query_key_value(q, "chunk", val, sizeof(val)) == ESP_OK) {
            chunk = (uint32_t)strtoul(val, NULL, 10);
        }
        if (httpd_query_key_value(q, "sclk_hz", val, sizeof(val)) == ESP_OK) {
            sclk_hz = (uint32_t)strtoul(val, NULL, 10);
        }
        if (httpd_query_key_value(q, "osr", val, sizeof(val)) == ESP_OK) {
            osr = (uint32_t)strtoul(val, NULL, 10);
        }
    }

    if (rate_hz < 500u)    rate_hz = 500u;
    if (rate_hz > 320000u) rate_hz = 320000u;
    if (chunk < 64u)       chunk   = 64u;
    if (chunk > 8192u)     chunk   = 8192u;

    if (!sigcap_state_lock(5000)) {
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "ADC busy"));
    }

    size_t tx_bytes = sizeof(sigcap_stream_chunk_hdr_t) + (size_t)chunk * sizeof(sigcap_sample_pair_t);
    uint8_t *tx_buf = malloc(tx_bytes);
    if (!tx_buf) {
        sigcap_state_unlock();
        return send_json_resp(req, "500 Internal Server Error", sigcap_json_error("oom", "No chunk tx buffer"));
    }

    ads8681w_t *ai = sigcap_state_adc_i();
    ads8681w_t *av = sigcap_state_adc_v();
    const sigcap_cal_t *cal = sigcap_state_cal();

    sigcap_stream_ctx_t *sctx = NULL;
    uint32_t eff_hz = rate_hz;
    uint32_t eff_osr = 1;
    esp_err_t err = sigcap_stream_start(ai, av, rate_hz, sclk_hz, osr, &sctx, &eff_hz, &eff_osr);
    if (err != ESP_OK) {
        free(tx_buf);
        sigcap_state_unlock();
        return send_json_resp(req, "500 Internal Server Error",
                              sigcap_json_error("stream_start_failed", esp_err_to_name(err)));
    }

    /* Build 68-byte stream prologue header carrying range + NVS calibration constants */
    sigcap_bin_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic             = SIGCAP_BIN_MAGIC;
    hdr.header_bytes      = (uint16_t)sizeof(hdr);
    hdr.format_version    = exact_gaps ? SIGCAP_STREAM_GAPS_VERSION : SIGCAP_STREAM_VERSION;
    hdr.sample_count      = 0u;
    hdr.requested_rate_hz = rate_hz;
    hdr.achieved_rate_hz  = eff_hz;
    hdr.dropped_samples   = 0u;
    hdr.iv_skew_ns        = 0;
    hdr.i_range_reg       = ai->cached_range_reg;
    hdr.v_range_reg       = av->cached_range_reg;
    hdr.capture_mode      = (uint8_t)SIGCAP_CAP_MODE_SPI_2SDO_LL;
    hdr.flags             = (uint8_t)((cal->valid ? 1u : 0u) | ((eff_osr > 1u) ? 2u : 0u));
    hdr.cal_version       = cal->version;
    hdr.i_zero_code       = (float)cal->i_zero_code;
    hdr.i_v_per_a         = (float)cal->i_v_per_a;
    hdr.i_polarity        = (float)cal->i_polarity;
    hdr.v_zero_code       = (float)cal->v_zero_code;
    hdr.v_v_per_v         = (float)cal->v_v_per_v;
    hdr.v_polarity        = (float)cal->v_polarity;
    hdr.payload_crc32     = 0u;
    hdr.header_crc32      = sigcap_crc32(0u, &hdr, sizeof(hdr) - sizeof(hdr.header_crc32));

    set_cors_headers(req);
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "X-Accel-Buffering", "no");
    char osr_hdr[16];
    snprintf(osr_hdr, sizeof(osr_hdr), "%" PRIu32, eff_osr);
    httpd_resp_set_hdr(req, "X-SigCap-OSR", osr_hdr);

    err = httpd_resp_send_chunk(req, (const char *)&hdr, (ssize_t)sizeof(hdr));

    uint32_t seq = 0;
    while (err == ESP_OK) {
        uint32_t dropped = 0;
        uint32_t ach_hz = eff_hz;
        sigcap_sample_pair_t *pairs_dst = (sigcap_sample_pair_t *)(tx_buf + sizeof(sigcap_stream_chunk_hdr_t));
        uint32_t got = sigcap_stream_read(sctx, pairs_dst, chunk, 2000, &dropped, &ach_hz);
        if (got == 0) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        sigcap_stream_chunk_hdr_t chdr = {
            .magic        = SIGCAP_CHUNK_MAGIC,
            .seq          = ++seq,
            .sample_count = (uint16_t)got,
            .dropped      = dropped > UINT16_MAX ? UINT16_MAX : (uint16_t)dropped,
            .achieved_hz  = exact_gaps ? dropped : ach_hz,
        };
        memcpy(tx_buf, &chdr, sizeof(chdr));
        size_t frame_len = sizeof(chdr) + (size_t)got * sizeof(sigcap_sample_pair_t);
        err = httpd_resp_send_chunk(req, (const char *)tx_buf, (ssize_t)frame_len);
    }

    sigcap_stream_stop(sctx);
    free(tx_buf);
    sigcap_state_unlock();
    return err;
}

static esp_err_t handle_capture_csv(httpd_req_t *req)
{
    if (!sigcap_state_lock(10000)) {
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "Capture buffer busy"));
    }

    sigcap_capture_result_t res;
    uint32_t cap_id = 0;
    if (!sigcap_state_get_last_capture(&res, &cap_id)) {
        sigcap_state_unlock();
        return send_json_resp(req, "404 Not Found", sigcap_json_error("no_capture", "No capture in buffer yet"));
    }

    uint32_t count = 0;
    const sigcap_sample_pair_t *pairs = sigcap_capture_get_buffer(&count);
    const sigcap_cal_t *cal = sigcap_state_cal();
    const double i_span = ads8681w_range_span_volts((uint8_t)res.i_range_reg, SIGCAP_ADC_VREF_V);
    const double v_span = ads8681w_range_span_volts((uint8_t)res.v_range_reg, SIGCAP_ADC_VREF_V);

    set_cors_headers(req);
    httpd_resp_set_type(req, "text/csv");

    char chunk[1024];
    int len = snprintf(chunk, sizeof(chunk),
                       "# board=%s rev=%s fw=%s capture_id=%" PRIu32 " mode=%s count=%" PRIu32
                       " req_hz=%" PRIu32 " ach_hz=%" PRIu32 " skew_ns=%" PRId32 "\n"
                       "index,i_code,v_code,i_amps,v_volts\n",
                       SIGCAP_BOARD_NAME, SIGCAP_BOARD_REV, SIGCAP_FW_VERSION, cap_id,
                       sigcap_capture_mode_name(res.mode), count,
                       res.requested_rate_hz, res.achieved_rate_hz, res.iv_skew_ns);
    esp_err_t err = httpd_resp_send_chunk(req, chunk, len);

    int pos = 0;
    for (uint32_t i = 0; err == ESP_OK && i < count; ++i) {
        double ia = sigcap_code_to_units(pairs[i].current_code, cal->i_zero_code, i_span, cal->i_v_per_a, cal->i_polarity);
        double vv = sigcap_code_to_units(pairs[i].voltage_code, cal->v_zero_code, v_span, cal->v_v_per_v, cal->v_polarity);
        int n = snprintf(chunk + pos, sizeof(chunk) - (size_t)pos,
                         "%" PRIu32 ",%u,%u,%.6f,%.4f\n",
                         i, pairs[i].current_code, pairs[i].voltage_code, ia, vv);
        pos += n;
        if (pos >= (int)sizeof(chunk) - 80) {
            err = httpd_resp_send_chunk(req, chunk, pos);
            pos = 0;
        }
    }
    if (err == ESP_OK && pos > 0) {
        err = httpd_resp_send_chunk(req, chunk, pos);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }

    sigcap_state_unlock();
    return err;
}

static esp_err_t handle_selftest(httpd_req_t *req)
{
    if (!sigcap_state_lock(30000)) {
        return send_json_resp(req, "409 Conflict", sigcap_json_error("busy", "ADC busy"));
    }
    sigcap_selftest_summary_t s = sigcap_selftest_run_all(sigcap_state_adc_i(),
                                                          sigcap_state_adc_v(),
                                                          sigcap_state_cal());
    sigcap_state_unlock();
    return send_json_resp(req, "200 OK", sigcap_json_selftest(&s));
}

static void reboot_timer_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

static esp_err_t handle_reboot(httpd_req_t *req)
{
    if (!s_reboot_timer) {
        esp_timer_create_args_t args = {.callback = reboot_timer_cb, .name = "http_reboot"};
        esp_timer_create(&args, &s_reboot_timer);
    }
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddBoolToObject(resp, "rebooting", true);
    esp_err_t err = send_json_resp(req, "200 OK", resp);
    if (s_reboot_timer) {
        esp_timer_start_once(s_reboot_timer, 250000ULL);
    }
    return err;
}

bool sigcap_http_is_running(void)
{
    return s_httpd != NULL;
}

esp_err_t sigcap_http_start(void)
{
    if (s_httpd) return ESP_OK;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port       = 80;
    cfg.core_id           = 0; /* Keep HTTP/LwIP strictly on Core 0 so Core 1 is dedicated to ADC ISR */
    cfg.stack_size        = 12288;
    cfg.max_uri_handlers  = 28;
    cfg.max_resp_headers  = 16;
    cfg.send_wait_timeout = 3;
    cfg.recv_wait_timeout = 5;
    cfg.lru_purge_enable  = true;
    cfg.uri_match_fn      = httpd_uri_match_wildcard;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t uris[] = {
        {.uri = "/api/ota",          .method = HTTP_GET,  .handler = sigcap_ota_status},
        {.uri = "/api/ota",          .method = HTTP_POST, .handler = sigcap_ota_upload},
        {.uri = "/api/ota/confirm",  .method = HTTP_POST, .handler = sigcap_ota_confirm},
        {.uri = "/*",                  .method = HTTP_OPTIONS, .handler = handle_options},
        {.uri = "/",                   .method = HTTP_GET,     .handler = handle_root},
        {.uri = "/api/telemetry",      .method = HTTP_GET,     .handler = handle_telemetry},
        {.uri = "/api/telemetry",      .method = HTTP_POST,    .handler = handle_telemetry},
        {.uri = "/api/status",         .method = HTTP_GET,     .handler = handle_status},
        {.uri = "/api/wifi",           .method = HTTP_GET,     .handler = handle_wifi_get},
        {.uri = "/api/wifi/scan",      .method = HTTP_GET,     .handler = handle_wifi_scan},
        {.uri = "/api/wifi",           .method = HTTP_POST,    .handler = handle_wifi_post},
        {.uri = "/api/wifi",           .method = HTTP_DELETE,  .handler = handle_wifi_delete},
        {.uri = "/api/adc/regs",       .method = HTTP_GET,     .handler = handle_adc_regs},
        {.uri = "/api/adc/read",       .method = HTTP_GET,     .handler = handle_adc_read},
        {.uri = "/api/adc/config",     .method = HTTP_POST,    .handler = handle_adc_config},
        {.uri = "/api/adc/testpat",    .method = HTTP_POST,    .handler = handle_adc_testpat},
        {.uri = "/api/cal",            .method = HTTP_GET,     .handler = handle_cal_get},
        {.uri = "/api/cal",            .method = HTTP_POST,    .handler = handle_cal_post},
        {.uri = "/api/capture",        .method = HTTP_POST,    .handler = handle_capture_post},
        {.uri = "/api/capture/stream",    .method = HTTP_GET,     .handler = handle_capture_stream},
        {.uri = "/api/stream/continuous", .method = HTTP_GET,     .handler = handle_stream_continuous},
        {.uri = "/api/capture/last",   .method = HTTP_GET,     .handler = handle_capture_last},
        {.uri = "/api/capture/binary", .method = HTTP_GET,     .handler = handle_capture_binary},
        {.uri = "/api/capture/csv",    .method = HTTP_GET,     .handler = handle_capture_csv},
        {.uri = "/api/selftest",       .method = HTTP_POST,    .handler = handle_selftest},
        {.uri = "/api/reboot",         .method = HTTP_POST,    .handler = handle_reboot},
    };

    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); ++i) {
        httpd_register_uri_handler(s_httpd, &uris[i]);
    }
    ESP_LOGI(TAG, "HTTP REST/Binary API listening on port 80 (CORS + Local Network Access enabled)");
    return ESP_OK;
}

esp_err_t sigcap_http_stop(void)
{
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    return ESP_OK;
}
