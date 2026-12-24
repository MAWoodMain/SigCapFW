#include "sigcap_json.h"

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sigcap_board.h"
#include "sigcap_platform.h"
#include "sigcap_state.h"
#include "sigcap_stream.h"
#include "sigcap_telemetry.h"

#include <stdio.h>
#include <stdlib.h>

static cJSON *chan_stats_to_json(const sigcap_chan_stats_t *st, uint16_t range_reg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "range_reg", range_reg);
    cJSON_AddStringToObject(o, "range", ads8681w_range_name((uint8_t)range_reg));
    cJSON_AddNumberToObject(o, "min_code", st->min_code);
    cJSON_AddNumberToObject(o, "max_code", st->max_code);
    cJSON_AddNumberToObject(o, "mean_code", st->mean_code);
    cJSON_AddNumberToObject(o, "std_code", st->std_code);
    cJSON_AddNumberToObject(o, "mean_adc_mv", st->mean_adc_mv);
    cJSON_AddNumberToObject(o, "rms_noise_uv", st->rms_noise_uv);
    cJSON_AddNumberToObject(o, "mean_eng", st->mean_eng);
    cJSON_AddNumberToObject(o, "ac_rms_eng", st->ac_rms_eng);
    cJSON_AddNumberToObject(o, "pk_pk_eng", st->pk_pk_eng);
    return o;
}

static cJSON *adc_reg_to_json(const ads8681w_regs_t *r)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "device_id_lo", r->device_id_lo);
    cJSON_AddNumberToObject(o, "device_id_hi", r->device_id_hi);
    cJSON_AddNumberToObject(o, "device_addr", r->device_id_hi & 0x0Fu);
    cJSON_AddNumberToObject(o, "rst_pwrctl", r->rst_pwrctl);
    cJSON_AddNumberToObject(o, "sdi_ctl", r->sdi_ctl);
    cJSON_AddNumberToObject(o, "sdo_ctl", r->sdo_ctl);
    cJSON_AddNumberToObject(o, "dataout_ctl", r->dataout_ctl);
    cJSON_AddNumberToObject(o, "range_sel", r->range_sel);
    cJSON_AddStringToObject(o, "range_name", ads8681w_range_name((uint8_t)r->range_sel));
    cJSON_AddNumberToObject(o, "alarm", r->alarm);
    cJSON_AddBoolToObject(o, "active_vdd_low", (r->alarm & ADS8681W_ALARM_ACTIVE_VDD_L) != 0);
    cJSON_AddBoolToObject(o, "active_vdd_high", (r->alarm & ADS8681W_ALARM_ACTIVE_VDD_H) != 0);
    cJSON_AddBoolToObject(o, "tripped_vdd_low", (r->alarm & ADS8681W_ALARM_TRP_VDD_L) != 0);
    cJSON_AddBoolToObject(o, "tripped_vdd_high", (r->alarm & ADS8681W_ALARM_TRP_VDD_H) != 0);
    return o;
}

cJSON *sigcap_json_wifi_status(void)
{
    sigcap_wifi_status_t w;
    sigcap_wifi_get_status(&w);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "active", w.active);
    cJSON_AddStringToObject(o, "mode", w.mode);
    cJSON_AddBoolToObject(o, "connected", w.connected);
    cJSON_AddBoolToObject(o, "connecting", w.connecting);
    cJSON_AddStringToObject(o, "ssid", w.ssid);
    cJSON_AddBoolToObject(o, "has_password", w.has_password);
    cJSON_AddBoolToObject(o, "autoconnect", w.autoconnect);
    cJSON_AddStringToObject(o, "hostname", w.hostname);
    cJSON_AddStringToObject(o, "mdns_name", w.mdns_name);
    cJSON_AddStringToObject(o, "ip", w.ip);
    cJSON_AddStringToObject(o, "netmask", w.netmask);
    cJSON_AddStringToObject(o, "gateway", w.gw);
    cJSON_AddNumberToObject(o, "rssi", w.rssi);
    cJSON_AddNumberToObject(o, "channel", w.channel);
    cJSON_AddNumberToObject(o, "tx_power_dbm", w.tx_power_dbm);
    cJSON_AddNumberToObject(o, "last_disconnect_reason", w.last_disconnect_reason);
    cJSON_AddBoolToObject(o, "http_running", w.http_running);
    cJSON_AddNumberToObject(o, "http_port", w.http_port);

    if (w.http_running && w.ip[0] && w.ip[0] != '0') {
        char url[64];
        snprintf(url, sizeof(url), "http://%s", w.ip);
        cJSON_AddStringToObject(o, "http_url", url);
        snprintf(url, sizeof(url), "http://%s", w.mdns_name);
        cJSON_AddStringToObject(o, "mdns_url", url);
    }
    return o;
}

cJSON *sigcap_json_wifi_scan(const sigcap_wifi_ap_t *list, size_t count)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON *arr = cJSON_AddArrayToObject(root, "networks");
    for (size_t i = 0; i < count; ++i) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "ssid", list[i].ssid);
        cJSON_AddNumberToObject(item, "channel", list[i].channel);
        cJSON_AddNumberToObject(item, "rssi", list[i].rssi);
        cJSON_AddStringToObject(item, "auth", sigcap_wifi_auth_str(list[i].authmode));
        cJSON_AddItemToArray(arr, item);
    }
    return root;
}

cJSON *sigcap_json_cal(const sigcap_cal_t *cal)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "version", cal->version);
    cJSON_AddBoolToObject(o, "valid", cal->valid);
    cJSON_AddNumberToObject(o, "i_zero_code", cal->i_zero_code);
    cJSON_AddNumberToObject(o, "i_v_per_a", cal->i_v_per_a);
    cJSON_AddNumberToObject(o, "i_polarity", cal->i_polarity);
    cJSON_AddNumberToObject(o, "v_zero_code", cal->v_zero_code);
    cJSON_AddNumberToObject(o, "v_v_per_v", cal->v_v_per_v);
    cJSON_AddNumberToObject(o, "v_polarity", cal->v_polarity);
    return o;
}

cJSON *sigcap_json_adc_regs(const ads8681w_regs_t *i_regs, const ads8681w_regs_t *v_regs)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddItemToObject(root, "current", adc_reg_to_json(i_regs));
    cJSON_AddItemToObject(root, "voltage", adc_reg_to_json(v_regs));
    return root;
}

cJSON *sigcap_json_capture_summary(const sigcap_capture_result_t *res, uint32_t capture_id)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "capture_id", capture_id);
    cJSON_AddStringToObject(o, "mode", sigcap_capture_mode_name(res->mode));
    cJSON_AddNumberToObject(o, "sample_count", res->sample_count);
    cJSON_AddNumberToObject(o, "requested_rate_hz", res->requested_rate_hz);
    cJSON_AddNumberToObject(o, "achieved_rate_hz", res->achieved_rate_hz);
    cJSON_AddNumberToObject(o, "sclk_hz", res->sclk_hz);
    cJSON_AddNumberToObject(o, "eff_osr", res->eff_osr ? res->eff_osr : 1u);
    cJSON_AddNumberToObject(o, "elapsed_us", res->elapsed_us);
    cJSON_AddNumberToObject(o, "dropped_samples", res->dropped_samples);
    cJSON_AddNumberToObject(o, "rvs_timeouts", res->rvs_timeouts);
    cJSON_AddNumberToObject(o, "min_period_ns", res->min_period_ns);
    cJSON_AddNumberToObject(o, "max_period_ns", res->max_period_ns);
    cJSON_AddNumberToObject(o, "iv_skew_ns", res->iv_skew_ns);
    cJSON_AddBoolToObject(o, "buffer_in_psram", res->buffer_in_psram);
    cJSON_AddItemToObject(o, "current", chan_stats_to_json(&res->current, res->i_range_reg));
    cJSON_AddItemToObject(o, "voltage", chan_stats_to_json(&res->voltage, res->v_range_reg));
    cJSON_AddStringToObject(o, "binary_path", "/api/capture/binary");
    cJSON_AddStringToObject(o, "csv_path", "/api/capture/csv");
    return o;
}

cJSON *sigcap_json_selftest(const sigcap_selftest_summary_t *sum)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", sum->failed == 0);
    cJSON_AddNumberToObject(o, "total", sum->total);
    cJSON_AddNumberToObject(o, "passed", sum->passed);
    cJSON_AddNumberToObject(o, "warned", sum->warned);
    cJSON_AddNumberToObject(o, "failed", sum->failed);
    return o;
}

cJSON *sigcap_json_error(const char *code, const char *message)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", false);
    cJSON_AddStringToObject(o, "error", code ? code : "error");
    cJSON_AddStringToObject(o, "message", message ? message : "");
    return o;
}

cJSON *sigcap_json_telemetry(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "enabled", sigcap_telemetry_enabled());
    cJSON_AddNumberToObject(o, "port", SIGCAP_TELEMETRY_PORT);
    cJSON_AddNumberToObject(o, "interval_ms", 1000);
    return o;
}

cJSON *sigcap_json_status(void)
{
    sigcap_platform_info_t info;
    sigcap_platform_get_info(&info);

    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             info.mac[0], info.mac[1], info.mac[2], info.mac[3], info.mac[4], info.mac[5]);
    char rev_str[16];
    snprintf(rev_str, sizeof(rev_str), "v%u.%u", info.chip_rev / 100u, info.chip_rev % 100u);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddStringToObject(root, "board", SIGCAP_BOARD_NAME);
    cJSON_AddStringToObject(root, "rev", SIGCAP_BOARD_REV);
    cJSON_AddStringToObject(root, "module", SIGCAP_MODULE_NAME);
    cJSON_AddStringToObject(root, "fw_version", SIGCAP_FW_VERSION);
    cJSON_AddStringToObject(root, "idf_version", esp_get_idf_version());
    cJSON_AddStringToObject(root, "chip_rev", rev_str);
    cJSON_AddStringToObject(root, "mac", mac_str);
    cJSON_AddNumberToObject(root, "cpu_mhz", info.cpu_freq_mhz);
    cJSON_AddStringToObject(root, "reset_reason", sigcap_reset_reason_str(info.reset_reason));
    cJSON_AddNumberToObject(root, "flash_bytes", info.flash_bytes);
    cJSON_AddNumberToObject(root, "psram_bytes", (double)info.psram_bytes);
    cJSON_AddNumberToObject(root, "free_internal_bytes", (double)info.free_internal_bytes);
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    cJSON_AddNumberToObject(root, "largest_internal_bytes", heap_caps_get_largest_free_block(caps));
    cJSON_AddNumberToObject(root, "min_internal_bytes", heap_caps_get_minimum_free_size(caps));
    cJSON_AddNumberToObject(root, "task_count", uxTaskGetNumberOfTasks());
    cJSON_AddNumberToObject(root, "free_psram_bytes", (double)info.free_psram_bytes);
    cJSON_AddNumberToObject(root, "max_capture_pairs", (double)sigcap_capture_max_pairs());
    cJSON_AddStringToObject(root, "power_source", info.pwr_mux_st == 0 ? "USB" : "IRM");
    cJSON_AddBoolToObject(root, "boot_pressed", info.boot_gpio_level == 0);
    if (info.temp_valid) {
        cJSON_AddNumberToObject(root, "temp_c", info.temp_celsius);
    }

    cJSON_AddItemToObject(root, "telemetry", sigcap_json_telemetry());
    cJSON_AddItemToObject(root, "wifi", sigcap_json_wifi_status());

    ads8681w_t *ai = sigcap_state_adc_i();
    ads8681w_t *av = sigcap_state_adc_v();
    if (ai && av) {
        cJSON *adc = cJSON_AddObjectToObject(root, "adc");
        cJSON_AddNumberToObject(adc, "i_range_reg", ai->cached_range_reg);
        cJSON_AddStringToObject(adc, "i_range_name", ads8681w_range_name((uint8_t)ai->cached_range_reg));
        cJSON_AddNumberToObject(adc, "v_range_reg", av->cached_range_reg);
        cJSON_AddStringToObject(adc, "v_range_name", ads8681w_range_name((uint8_t)av->cached_range_reg));
    }

    sigcap_cal_t *cal = sigcap_state_cal();
    if (cal) {
        cJSON_AddItemToObject(root, "calibration", sigcap_json_cal(cal));
    }

    sigcap_capture_result_t last;
    uint32_t cap_id = 0;
    if (sigcap_state_get_last_capture(&last, &cap_id)) {
        cJSON_AddNumberToObject(root, "last_capture_id", cap_id);
        cJSON_AddNumberToObject(root, "last_capture_count", last.sample_count);
    } else {
        cJSON_AddNumberToObject(root, "last_capture_id", 0);
    }

    sigcap_stream_stats_t sst;
    sigcap_stream_get_last_stats(&sst);
    if (sst.valid) {
        cJSON *so = cJSON_AddObjectToObject(root, "stream_stats");
        cJSON_AddNumberToObject(so, "eff_rate_hz", sst.eff_rate_hz);
        cJSON_AddNumberToObject(so, "eff_osr", sst.eff_osr);
        cJSON_AddNumberToObject(so, "samples_produced", sst.samples_produced);
        cJSON_AddNumberToObject(so, "drop_late", sst.drop_late);
        cJSON_AddNumberToObject(so, "drop_rvs", sst.drop_rvs);
        cJSON_AddNumberToObject(so, "drop_sram", sst.drop_sram);
        cJSON_AddNumberToObject(so, "drop_psram", sst.drop_psram);
        cJSON_AddNumberToObject(so, "max_isr_ns", sst.max_isr_ns);
        cJSON_AddNumberToObject(so, "max_dt_ns", sst.max_dt_ns);
        cJSON_AddNumberToObject(so, "sram_peak", sst.sram_peak);
        cJSON_AddNumberToObject(so, "psram_peak", sst.psram_peak);
    }

    return root;
}

void sigcap_json_print_framed(cJSON *obj)
{
    if (!obj) return;
    char *str = cJSON_PrintUnformatted(obj);
    if (str) {
        printf("BEGIN_JSON\n%s\nEND_JSON\n", str);
        free(str);
    }
}
