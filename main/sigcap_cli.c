#include "sigcap_ota.h"
#include "sigcap_telemetry.h"
#include "sigcap_cli.h"
#include "sigcap_board.h"
#include "sigcap_capture.h"
#include "sigcap_json.h"
#include "sigcap_platform.h"
#include "sigcap_selftest.h"
#include "sigcap_state.h"
#include "sigcap_wifi.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_system.h"
#include "mbedtls/base64.h"

static ads8681w_t   *s_adc_i = NULL;
static ads8681w_t   *s_adc_v = NULL;
static sigcap_cal_t *s_cal   = NULL;

static sigcap_capture_mode_t parse_mode_arg(const char *m, bool *ok)
{
    *ok = true;
    if (strcmp(m, "bb") == 0)   return SIGCAP_CAP_MODE_BITBANG_1SDO;
    if (strcmp(m, "spi1") == 0) return SIGCAP_CAP_MODE_SPI_1SDO;
    if (strcmp(m, "dio") == 0)  return SIGCAP_CAP_MODE_SPI_2SDO_DIO;
    if (strcmp(m, "ll") == 0)   return SIGCAP_CAP_MODE_SPI_2SDO_LL;
    *ok = false;
    return SIGCAP_CAP_MODE_BITBANG_1SDO;
}

static int cmd_info(int argc, char **argv)
{
    (void)argc; (void)argv;
    sigcap_platform_info_t info;
    sigcap_platform_get_info(&info);
    sigcap_platform_print_info(&info);
    sigcap_cal_print(s_cal);

    sigcap_wifi_status_t w;
    sigcap_wifi_get_status(&w);
    printf("Wi-Fi: mode=%s connected=%s ssid='%s' ip=%s mdns=%s tx=%ddBm http=%s autoconnect=%s\n",
           w.mode, w.connected ? "yes" : "no", w.ssid, w.ip, w.mdns_name,
           w.tx_power_dbm, w.http_running ? "on:80" : "off", w.autoconnect ? "on" : "off");
    return 0;
}

static int cmd_memtest(int argc, char **argv)
{
    size_t kib = 512;
    if (argc >= 2) {
        long v = strtol(argv[1], NULL, 10);
        if (v > 0) kib = (size_t)v;
    }
    sigcap_psram_test_result_t res;
    esp_err_t err = sigcap_platform_test_psram(kib * 1024u, &res);
    if (err != ESP_OK) {
        printf("PSRAM memtest failed to start: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("PSRAM memtest: %u KiB | %s | errors=%" PRIu32 " | W=%.1f MB/s | R=%.1f MB/s\n",
           (unsigned)(res.tested_bytes / 1024u),
           res.passed ? "PASS" : "FAIL",
           res.error_count, res.write_mb_s, res.read_mb_s);
    return res.passed ? 0 : 1;
}

static int cmd_selftest(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (!sigcap_state_lock(30000)) {
        printf("ADC busy\n");
        return 1;
    }
    sigcap_selftest_summary_t s = sigcap_selftest_run_all(s_adc_i, s_adc_v, s_cal);
    sigcap_state_unlock();
    return (s.failed == 0) ? 0 : 1;
}

static int cmd_bench(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (!sigcap_state_lock(30000)) {
        printf("ADC busy\n");
        return 1;
    }
    sigcap_selftest_run_benchmark(s_adc_i, s_adc_v, s_cal);
    sigcap_state_unlock();
    return 0;
}

static int cmd_adc(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage:\n"
               "  adc init\n"
               "  adc pins\n"
               "  adc regs [i|v|both]\n"
               "  adc read [count]\n"
               "  adc range <i|v|both> <0..11>\n"
               "  adc testpat [i|v|both]\n");
        return 1;
    }

    if (!sigcap_state_lock(10000)) {
        printf("ADC busy\n");
        return 1;
    }

    int rc = 0;
    if (strcmp(argv[1], "init") == 0) {
        esp_err_t ei = ads8681w_configure_defaults(s_adc_i);
        esp_err_t ev = ads8681w_configure_defaults(s_adc_v);
        printf("Current (U7) init: %s\n", esp_err_to_name(ei));
        printf("Voltage (U8) init: %s\n", esp_err_to_name(ev));
        rc = (ei == ESP_OK && ev == ESP_OK) ? 0 : 1;
    } else if (strcmp(argv[1], "pins") == 0) {
        ads8681w_pin_state_t pi = ads8681w_read_pins(s_adc_i);
        ads8681w_pin_state_t pv = ads8681w_read_pins(s_adc_v);
        printf("Current (U7): RVS(G%d)=%d SDO0(G%d)=%d SDO1(G%d)=%d\n",
               s_adc_i->cfg.gpio_rvs, pi.rvs, s_adc_i->cfg.gpio_sdo0, pi.sdo0, s_adc_i->cfg.gpio_sdo1, pi.sdo1);
        printf("Voltage (U8): RVS(G%d)=%d SDO0(G%d)=%d SDO1(G%d)=%d\n",
               s_adc_v->cfg.gpio_rvs, pv.rvs, s_adc_v->cfg.gpio_sdo0, pv.sdo0, s_adc_v->cfg.gpio_sdo1, pv.sdo1);
    } else if (strcmp(argv[1], "regs") == 0) {
        const char *which = (argc >= 3) ? argv[2] : "both";
        if (strcmp(which, "i") == 0 || strcmp(which, "both") == 0) {
            ads8681w_regs_t r;
            esp_err_t e = ads8681w_dump_regs(s_adc_i, &r);
            if (e == ESP_OK) ads8681w_print_regs(s_adc_i, &r);
            else { printf("U7 dump error: %s\n", esp_err_to_name(e)); rc = 1; }
        }
        if (strcmp(which, "v") == 0 || strcmp(which, "both") == 0) {
            ads8681w_regs_t r;
            esp_err_t e = ads8681w_dump_regs(s_adc_v, &r);
            if (e == ESP_OK) ads8681w_print_regs(s_adc_v, &r);
            else { printf("U8 dump error: %s\n", esp_err_to_name(e)); rc = 1; }
        }
    } else if (strcmp(argv[1], "read") == 0) {
        int n = (argc >= 3) ? atoi(argv[2]) : 5;
        if (n < 1) n = 1;
        if (n > 100) n = 100;
        const double i_span = ads8681w_range_span_volts((uint8_t)s_adc_i->cached_range_reg, SIGCAP_ADC_VREF_V);
        const double v_span = ads8681w_range_span_volts((uint8_t)s_adc_v->cached_range_reg, SIGCAP_ADC_VREF_V);

        uint16_t dummy = 0;
        ads8681w_bb_read16_single(s_adc_i, &dummy, NULL);
        ads8681w_bb_read16_single(s_adc_v, &dummy, NULL);

        printf("  # | I_code (hex)  I_adc(mV)   I(A)    | V_code (hex)  V_adc(mV)   V(V)     | tconv(ns)\n");
        for (int k = 0; k < n; ++k) {
            uint16_t ci = 0, cv = 0;
            uint32_t ti = 0, tv = 0;
            esp_err_t ei = ads8681w_bb_read16_single(s_adc_i, &ci, &ti);
            esp_err_t ev = ads8681w_bb_read16_single(s_adc_v, &cv, &tv);
            if (ei != ESP_OK || ev != ESP_OK) {
                printf("  %2d | READ ERROR (I=%s, V=%s)\n", k, esp_err_to_name(ei), esp_err_to_name(ev));
                rc = 1;
                break;
            }
            double iv_mv = ads8681w_code_to_volts(ci, (uint8_t)s_adc_i->cached_range_reg, SIGCAP_ADC_VREF_V) * 1000.0;
            double vv_mv = ads8681w_code_to_volts(cv, (uint8_t)s_adc_v->cached_range_reg, SIGCAP_ADC_VREF_V) * 1000.0;
            double ia = sigcap_code_to_units(ci, s_cal->i_zero_code, i_span, s_cal->i_v_per_a, s_cal->i_polarity);
            double vv = sigcap_code_to_units(cv, s_cal->v_zero_code, v_span, s_cal->v_v_per_v, s_cal->v_polarity);
            printf("  %2d | %5u (0x%04X) %+8.3f %+8.4f | %5u (0x%04X) %+8.3f %+8.3f | I:%" PRIu32 " V:%" PRIu32 "\n",
                   k, ci, ci, iv_mv, ia, cv, cv, vv_mv, vv, ti, tv);
        }
    } else if (strcmp(argv[1], "range") == 0 && argc >= 4) {
        const char *which = argv[2];
        uint16_t val = (uint16_t)strtoul(argv[3], NULL, 0);
        if (strcmp(which, "i") == 0 || strcmp(which, "both") == 0) {
            esp_err_t e = ads8681w_set_range(s_adc_i, val);
            printf("U7 range -> 0x%04X (%s): %s\n", val, ads8681w_range_name((uint8_t)val), esp_err_to_name(e));
            if (e != ESP_OK) rc = 1;
        }
        if (strcmp(which, "v") == 0 || strcmp(which, "both") == 0) {
            esp_err_t e = ads8681w_set_range(s_adc_v, val);
            printf("U8 range -> 0x%04X (%s): %s\n", val, ads8681w_range_name((uint8_t)val), esp_err_to_name(e));
            if (e != ESP_OK) rc = 1;
        }
    } else if (strcmp(argv[1], "testpat") == 0) {
        const char *which = (argc >= 3) ? argv[2] : "both";
        bool ok = true;
        if (strcmp(which, "i") == 0 || strcmp(which, "both") == 0) {
            ok = sigcap_selftest_adc_patterns(s_adc_i, true) && ok;
        }
        if (strcmp(which, "v") == 0 || strcmp(which, "both") == 0) {
            ok = sigcap_selftest_adc_patterns(s_adc_v, true) && ok;
        }
        rc = ok ? 0 : 1;
    } else {
        printf("Unknown adc subcommand '%s'\n", argv[1]);
        rc = 1;
    }

    sigcap_state_unlock();
    return rc;
}

static int cmd_capture(int argc, char **argv)
{
    uint32_t count = 4096;
    uint32_t rate_hz = 1000;
    uint32_t sclk_hz = 20000000;
    sigcap_capture_mode_t mode = SIGCAP_CAP_MODE_BITBANG_1SDO;
    const char *fmt = "summary";

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            count = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
            rate_hz = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            sclk_hz = (uint32_t)(strtod(argv[++i], NULL) * 1e6);
        } else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            bool ok = false;
            mode = parse_mode_arg(argv[++i], &ok);
            if (!ok) {
                printf("Unknown mode (use bb, spi1, dio, ll)\n");
                return 1;
            }
        } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
            fmt = argv[++i];
        } else {
            printf("Usage: capture [-n pairs] [-r rate_hz] [-m bb|spi1|dio|ll] [-s sclk_mhz] [-f summary|csv|b64]\n");
            return 1;
        }
    }

    if (count == 0 || count > sigcap_capture_max_pairs()) {
        printf("Invalid count %" PRIu32 " (max %u)\n", count, (unsigned)sigcap_capture_max_pairs());
        return 1;
    }

    sigcap_capture_result_t res;
    esp_err_t err = sigcap_state_capture(mode, count, rate_hz, sclk_hz, &res, NULL);
    if (err != ESP_OK) {
        printf("Capture failed: %s\n", esp_err_to_name(err));
        return 1;
    }

    if (strcmp(fmt, "csv") == 0) {
        sigcap_capture_export_csv(&res, s_cal);
    } else if (strcmp(fmt, "b64") == 0) {
        sigcap_capture_export_b64(&res, s_cal);
    } else {
        sigcap_capture_print_summary(&res, s_cal);
    }
    return 0;
}

static int cmd_cal(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "show") == 0) {
        sigcap_cal_print(s_cal);
        return 0;
    }
    if (!sigcap_state_lock(10000)) {
        printf("ADC busy\n");
        return 1;
    }
    int rc = 0;
    if (strcmp(argv[1], "reset") == 0) {
        sigcap_cal_erase();
        sigcap_cal_set_nominal(s_cal);
        printf("Calibration reset to nominal REV A defaults.\n");
        sigcap_cal_print(s_cal);
    } else if (strcmp(argv[1], "zero") == 0) {
        sigcap_capture_result_t res;
        esp_err_t err = sigcap_state_capture(SIGCAP_CAP_MODE_BITBANG_1SDO, 1024, 1000, 1000000, &res, NULL);
        if (err != ESP_OK) {
            printf("Zero capture failed: %s\n", esp_err_to_name(err));
            rc = 1;
        } else {
            const char *which = (argc >= 3) ? argv[2] : "both";
            if (strcmp(which, "i") == 0 || strcmp(which, "both") == 0) s_cal->i_zero_code = res.current.mean_code;
            if (strcmp(which, "v") == 0 || strcmp(which, "both") == 0) s_cal->v_zero_code = res.voltage.mean_code;
            s_cal->valid = true;
            err = sigcap_cal_save(s_cal);
            printf("Zero calibration saved (%s).\n", esp_err_to_name(err));
            sigcap_cal_print(s_cal);
            if (err != ESP_OK) rc = 1;
        }
    } else if (strcmp(argv[1], "scale") == 0 && argc >= 4) {
        const char *which = argv[2];
        double ref_val = strtod(argv[3], NULL);
        if (ref_val <= 0.0) {
            printf("Reference RMS value must be > 0\n");
            rc = 1;
        } else {
            sigcap_capture_result_t res;
            esp_err_t err = sigcap_state_capture(SIGCAP_CAP_MODE_SPI_2SDO_LL, 4096, 10000, 20000000, &res, NULL);
            if (err != ESP_OK) {
                printf("Scale capture failed: %s\n", esp_err_to_name(err));
                rc = 1;
            } else {
                if (strcmp(which, "i") == 0)      s_cal->i_v_per_a = (res.current.rms_noise_uv * 1e-6) / ref_val;
                else if (strcmp(which, "v") == 0) s_cal->v_v_per_v = (res.voltage.rms_noise_uv * 1e-6) / ref_val;
                else { printf("Specify channel 'i' or 'v'\n"); rc = 1; }
                if (rc == 0) {
                    s_cal->valid = true;
                    err = sigcap_cal_save(s_cal);
                    printf("Scale calibration saved (%s).\n", esp_err_to_name(err));
                    sigcap_cal_print(s_cal);
                    if (err != ESP_OK) rc = 1;
                }
            }
        }
    } else {
        printf("Usage: cal show | cal zero [i|v|both] | cal scale <i|v> <ref_rms> | cal reset\n");
        rc = 1;
    }
    sigcap_state_unlock();
    return rc;
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage:\n"
               "  wifi status\n"
               "  wifi scan\n"
               "  wifi set <ssid> [password] [autoconnect:0|1] [tx_dbm:8..20]\n"
               "  wifi sta <ssid> [password]\n"
               "  wifi ap [ssid] [password]\n"
               "  wifi clear\n"
               "  wifi off\n");
        return 1;
    }
    if (strcmp(argv[1], "status") == 0) {
        sigcap_wifi_status_t w;
        sigcap_wifi_get_status(&w);
        printf("Wi-Fi status: mode=%s active=%d connected=%d ssid='%s' ip=%s mdns=%s rssi=%d ch=%u tx=%ddBm http=%d autoconn=%d\n",
               w.mode, w.active, w.connected, w.ssid, w.ip, w.mdns_name,
               w.rssi, w.channel, w.tx_power_dbm, w.http_running, w.autoconnect);
        return 0;
    }
    if (strcmp(argv[1], "scan") == 0) {
        return (sigcap_wifi_scan_once() == ESP_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "set") == 0 && argc >= 3) {
        sigcap_wifi_cfg_t cfg;
        sigcap_wifi_cfg_load(&cfg);
        strncpy(cfg.ssid, argv[2], sizeof(cfg.ssid) - 1);
        cfg.ssid[sizeof(cfg.ssid) - 1] = '\0';
        cfg.password[0] = '\0';
        if (argc >= 4) {
            strncpy(cfg.password, argv[3], sizeof(cfg.password) - 1);
            cfg.password[sizeof(cfg.password) - 1] = '\0';
        }
        cfg.autoconnect = (argc >= 5) ? (atoi(argv[4]) != 0) : true;
        if (argc >= 6) cfg.tx_power_dbm = (int8_t)atoi(argv[5]);

        esp_err_t err = sigcap_wifi_cfg_save(&cfg);
        if (err != ESP_OK) {
            printf("Save failed: %s\n", esp_err_to_name(err));
            return 1;
        }
        printf("Saved Wi-Fi credentials for '%s' (autoconnect=%d, tx=%d dBm). Connecting...\n",
               cfg.ssid, cfg.autoconnect, cfg.tx_power_dbm);
        err = sigcap_wifi_start_sta(cfg.ssid, cfg.password, true, 15000);
        sigcap_wifi_status_t w;
        sigcap_wifi_get_status(&w);
        printf("Result: %s | IP=%s | mDNS=http://%s | RSSI=%d dBm\n",
               esp_err_to_name(err), w.ip, w.mdns_name, w.rssi);
        return (err == ESP_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "sta") == 0 && argc >= 3) {
        const char *pass = (argc >= 4) ? argv[3] : "";
        esp_err_t err = sigcap_wifi_start_sta(argv[2], pass, true, 15000);
        sigcap_wifi_status_t w;
        sigcap_wifi_get_status(&w);
        printf("STA connect: %s | IP=%s | mDNS=http://%s\n", esp_err_to_name(err), w.ip, w.mdns_name);
        return (err == ESP_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "ap") == 0) {
        const char *ssid = (argc >= 3) ? argv[2] : NULL;
        const char *pass = (argc >= 4) ? argv[3] : NULL;
        esp_err_t err = sigcap_wifi_start_ap(ssid, pass);
        sigcap_wifi_status_t w;
        sigcap_wifi_get_status(&w);
        printf("SoftAP: %s | SSID='%s' | IP=%s | mDNS=http://%s\n",
               esp_err_to_name(err), w.ssid, w.ip, w.mdns_name);
        return (err == ESP_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "clear") == 0) {
        sigcap_wifi_stop();
        sigcap_wifi_cfg_clear();
        printf("Cleared saved Wi-Fi credentials and stopped Wi-Fi.\n");
        return 0;
    }
    if (strcmp(argv[1], "off") == 0) {
        sigcap_wifi_stop();
        printf("Wi-Fi stopped.\n");
        return 0;
    }
    printf("Unknown wifi subcommand '%s'\n", argv[1]);
    return 1;
}

/*
 * Machine-friendly JSON API over USB Serial/JTAG for WebSerial clients.
 * Every response is framed with BEGIN_JSON / END_JSON (or BEGIN_SIGCAP_B64 / END_SIGCAP_B64).
 */
static int cmd_api(int argc, char **argv)
{
    if (argc < 2) {
        cJSON *o = sigcap_json_error("usage",
            "api status | api ota <pair|disable> | api telemetry <get|on|off> | api log <quiet|info> | api wifi <get|scan|set|json|ap|clear|off> | "
            "api adc <regs|read|config|testpat> | api cal <get|zero|reset> | "
            "api capture [-n N] [-r Hz] [-m bb|spi1|dio|ll] [-s MHz] [-f json|b64] | api selftest");
        sigcap_json_print_framed(o);
        cJSON_Delete(o);
        return 1;
    }

    if (argc == 3 && strcmp(argv[1], "ota") == 0)
    {
        return sigcap_ota_console(argv[2]);
    }

    if (strcmp(argv[1], "status") == 0) {
        cJSON *o = sigcap_json_status();
        sigcap_json_print_framed(o);
        cJSON_Delete(o);
        return 0;
    }

    if (!strcmp(argv[1], "telemetry")) {
        esp_err_t err = ESP_ERR_INVALID_ARG;
        if (argc == 3) {
            if (!strcmp(argv[2], "get")) err = ESP_OK;
            if (!strcmp(argv[2], "on")) err = sigcap_telemetry_set(true);
            if (!strcmp(argv[2], "off")) err = sigcap_telemetry_set(false);
        }
        cJSON *o = err == ESP_OK ? sigcap_json_telemetry()
                                 : sigcap_json_error("telemetry", esp_err_to_name(err));
        sigcap_json_print_framed(o);
        cJSON_Delete(o);
        return err != ESP_OK;
    }

    if (strcmp(argv[1], "log") == 0 && argc >= 3) {
        esp_log_level_t lvl = (strcmp(argv[2], "quiet") == 0) ? ESP_LOG_WARN : ESP_LOG_INFO;
        esp_log_level_set("*", lvl);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", true);
        cJSON_AddStringToObject(o, "log_level", (lvl == ESP_LOG_WARN) ? "quiet" : "info");
        sigcap_json_print_framed(o);
        cJSON_Delete(o);
        return 0;
    }

    if (strcmp(argv[1], "wifi") == 0 && argc >= 3) {
        if (strcmp(argv[2], "get") == 0) {
            cJSON *o = sigcap_json_wifi_status();
            cJSON_AddBoolToObject(o, "ok", true);
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return 0;
        }
        if (strcmp(argv[2], "scan") == 0) {
            sigcap_wifi_ap_t list[SIGCAP_WIFI_MAX_SCAN_RESULTS];
            size_t count = 0;
            esp_err_t err = sigcap_wifi_scan(list, SIGCAP_WIFI_MAX_SCAN_RESULTS, &count);
            cJSON *o = (err == ESP_OK) ? sigcap_json_wifi_scan(list, count)
                                       : sigcap_json_error("scan_failed", esp_err_to_name(err));
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return (err == ESP_OK) ? 0 : 1;
        }
        if ((strcmp(argv[2], "json") == 0 || strcmp(argv[2], "b64") == 0) && argc >= 4) {
            /* Accept either base64-encoded JSON (preferred for WebSerial: immune to spaces/quotes)
               or direct JSON string. */
            char json_buf[512];
            const char *json_str = argv[3];
            if (strcmp(argv[2], "b64") == 0) {
                size_t olen = 0;
                int rc_b64 = mbedtls_base64_decode((unsigned char *)json_buf, sizeof(json_buf) - 1,
                                                   &olen, (const unsigned char *)argv[3], strlen(argv[3]));
                if (rc_b64 != 0) {
                    cJSON *o = sigcap_json_error("bad_b64", "Invalid base64 JSON payload");
                    sigcap_json_print_framed(o);
                    cJSON_Delete(o);
                    return 1;
                }
                json_buf[olen] = '\0';
                json_str = json_buf;
            }
            cJSON *in = cJSON_Parse(json_str);
            if (!in) {
                cJSON *o = sigcap_json_error("bad_json", "Invalid JSON payload");
                sigcap_json_print_framed(o);
                cJSON_Delete(o);
                return 1;
            }
            sigcap_wifi_cfg_t cfg;
            sigcap_wifi_cfg_load(&cfg);
            cJSON *v;
            if (cJSON_IsString(v = cJSON_GetObjectItem(in, "ssid"))) {
                strncpy(cfg.ssid, v->valuestring, sizeof(cfg.ssid) - 1);
                cfg.ssid[sizeof(cfg.ssid) - 1] = '\0';
            }
            if (cJSON_IsString(v = cJSON_GetObjectItem(in, "password"))) {
                strncpy(cfg.password, v->valuestring, sizeof(cfg.password) - 1);
                cfg.password[sizeof(cfg.password) - 1] = '\0';
            }
            if (cJSON_IsString(v = cJSON_GetObjectItem(in, "hostname")) && v->valuestring[0]) {
                strncpy(cfg.hostname, v->valuestring, sizeof(cfg.hostname) - 1);
                cfg.hostname[sizeof(cfg.hostname) - 1] = '\0';
            }
            if (cJSON_IsBool(v = cJSON_GetObjectItem(in, "autoconnect"))) cfg.autoconnect = cJSON_IsTrue(v);
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(in, "tx_power_dbm"))) cfg.tx_power_dbm = (int8_t)v->valueint;
            bool do_connect = cJSON_IsBool(v = cJSON_GetObjectItem(in, "connect")) ? cJSON_IsTrue(v) : true;
            cJSON_Delete(in);

            esp_err_t err = sigcap_wifi_cfg_save(&cfg);
            if (err == ESP_OK && do_connect && cfg.ssid[0] != '\0') {
                err = sigcap_wifi_start_sta(cfg.ssid, cfg.password, true, 15000);
            }
            cJSON *o = sigcap_json_wifi_status();
            cJSON_AddBoolToObject(o, "ok", err == ESP_OK);
            if (err != ESP_OK) cJSON_AddStringToObject(o, "error", esp_err_to_name(err));
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return (err == ESP_OK) ? 0 : 1;
        }
        if (strcmp(argv[2], "set") == 0 && argc >= 4) {
            sigcap_wifi_cfg_t cfg;
            sigcap_wifi_cfg_load(&cfg);
            strncpy(cfg.ssid, argv[3], sizeof(cfg.ssid) - 1);
            cfg.ssid[sizeof(cfg.ssid) - 1] = '\0';
            cfg.password[0] = '\0';
            if (argc >= 5) {
                strncpy(cfg.password, argv[4], sizeof(cfg.password) - 1);
                cfg.password[sizeof(cfg.password) - 1] = '\0';
            }
            cfg.autoconnect = (argc >= 6) ? (atoi(argv[5]) != 0) : true;
            if (argc >= 7) cfg.tx_power_dbm = (int8_t)atoi(argv[6]);

            esp_err_t err = sigcap_wifi_cfg_save(&cfg);
            if (err == ESP_OK) {
                err = sigcap_wifi_start_sta(cfg.ssid, cfg.password, true, 15000);
            }
            cJSON *o = sigcap_json_wifi_status();
            cJSON_AddBoolToObject(o, "ok", err == ESP_OK);
            if (err != ESP_OK) cJSON_AddStringToObject(o, "error", esp_err_to_name(err));
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return (err == ESP_OK) ? 0 : 1;
        }
        if (strcmp(argv[2], "ap") == 0) {
            const char *ssid = (argc >= 4) ? argv[3] : NULL;
            const char *pass = (argc >= 5) ? argv[4] : NULL;
            esp_err_t err = sigcap_wifi_start_ap(ssid, pass);
            cJSON *o = sigcap_json_wifi_status();
            cJSON_AddBoolToObject(o, "ok", err == ESP_OK);
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return (err == ESP_OK) ? 0 : 1;
        }
        if (strcmp(argv[2], "clear") == 0) {
            sigcap_wifi_stop();
            sigcap_wifi_cfg_clear();
            cJSON *o = sigcap_json_wifi_status();
            cJSON_AddBoolToObject(o, "ok", true);
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return 0;
        }
        if (strcmp(argv[2], "off") == 0) {
            sigcap_wifi_stop();
            cJSON *o = sigcap_json_wifi_status();
            cJSON_AddBoolToObject(o, "ok", true);
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return 0;
        }
    }

    if (strcmp(argv[1], "adc") == 0 && argc >= 3) {
        if (!sigcap_state_lock(10000)) {
            cJSON *o = sigcap_json_error("busy", "ADC busy");
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return 1;
        }
        cJSON *o = NULL;
        int rc = 0;
        if (strcmp(argv[2], "regs") == 0) {
            ads8681w_regs_t ri, rv;
            esp_err_t ei = ads8681w_dump_regs(s_adc_i, &ri);
            esp_err_t ev = ads8681w_dump_regs(s_adc_v, &rv);
            if (ei == ESP_OK && ev == ESP_OK) o = sigcap_json_adc_regs(&ri, &rv);
            else { o = sigcap_json_error("adc_read_failed", esp_err_to_name(ei != ESP_OK ? ei : ev)); rc = 1; }
        } else if (strcmp(argv[2], "config") == 0 && argc >= 5) {
            uint16_t ir = (uint16_t)strtoul(argv[3], NULL, 0);
            uint16_t vr = (uint16_t)strtoul(argv[4], NULL, 0);
            esp_err_t ei = ads8681w_set_range(s_adc_i, ir);
            esp_err_t ev = ads8681w_set_range(s_adc_v, vr);
            ads8681w_regs_t ri, rv;
            if (ei == ESP_OK && ev == ESP_OK &&
                ads8681w_dump_regs(s_adc_i, &ri) == ESP_OK &&
                ads8681w_dump_regs(s_adc_v, &rv) == ESP_OK) {
                o = sigcap_json_adc_regs(&ri, &rv);
            } else {
                o = sigcap_json_error("adc_config_failed", esp_err_to_name(ei != ESP_OK ? ei : ev));
                rc = 1;
            }
        } else if (strcmp(argv[2], "clear_alarms") == 0) {
            esp_err_t ei = ads8681w_clear_alarms(s_adc_i, NULL, NULL);
            esp_err_t ev = ads8681w_clear_alarms(s_adc_v, NULL, NULL);
            ads8681w_regs_t ri, rv;
            if (ei == ESP_OK && ev == ESP_OK &&
                ads8681w_dump_regs(s_adc_i, &ri) == ESP_OK &&
                ads8681w_dump_regs(s_adc_v, &rv) == ESP_OK) {
                o = sigcap_json_adc_regs(&ri, &rv);
            } else {
                o = sigcap_json_error("adc_clear_failed", esp_err_to_name(ei != ESP_OK ? ei : ev));
                rc = 1;
            }
        } else if (strcmp(argv[2], "testpat") == 0) {
            bool ok_i = sigcap_selftest_adc_patterns(s_adc_i, false);
            bool ok_v = sigcap_selftest_adc_patterns(s_adc_v, false);
            o = cJSON_CreateObject();
            cJSON_AddBoolToObject(o, "ok", ok_i && ok_v);
            cJSON_AddBoolToObject(o, "current_ok", ok_i);
            cJSON_AddBoolToObject(o, "voltage_ok", ok_v);
            rc = (ok_i && ok_v) ? 0 : 1;
        } else {
            o = sigcap_json_error("bad_cmd", "Use: api adc regs|config <ir> <vr>|clear_alarms|testpat");
            rc = 1;
        }
        sigcap_state_unlock();
        sigcap_json_print_framed(o);
        cJSON_Delete(o);
        return rc;
    }

    if (strcmp(argv[1], "cal") == 0 && argc >= 3) {
        if (!sigcap_state_lock(10000)) {
            cJSON *o = sigcap_json_error("busy", "ADC busy");
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return 1;
        }
        cJSON *o = NULL;
        int rc = 0;
        if (strcmp(argv[2], "get") == 0) {
            o = sigcap_json_cal(s_cal);
            cJSON_AddBoolToObject(o, "ok", true);
        } else if (strcmp(argv[2], "zero") == 0) {
            const char *ch = (argc >= 4) ? argv[3] : "both";
            sigcap_capture_result_t r;
            esp_err_t e = sigcap_state_capture(SIGCAP_CAP_MODE_BITBANG_1SDO, 1024, 1000, 1000000, &r, NULL);
            if (e == ESP_OK) {
                if (strcmp(ch, "i") == 0 || strcmp(ch, "both") == 0) s_cal->i_zero_code = r.current.mean_code;
                if (strcmp(ch, "v") == 0 || strcmp(ch, "both") == 0) s_cal->v_zero_code = r.voltage.mean_code;
                s_cal->valid = true;
                e = sigcap_cal_save(s_cal);
            }
            if (e == ESP_OK) { o = sigcap_json_cal(s_cal); cJSON_AddBoolToObject(o, "ok", true); }
            else { o = sigcap_json_error("cal_failed", esp_err_to_name(e)); rc = 1; }
        } else if (strcmp(argv[2], "reset") == 0) {
            sigcap_cal_erase();
            sigcap_cal_set_nominal(s_cal);
            o = sigcap_json_cal(s_cal);
            cJSON_AddBoolToObject(o, "ok", true);
        } else {
            o = sigcap_json_error("bad_cmd", "Use: api cal get|zero [i|v|both]|reset");
            rc = 1;
        }
        sigcap_state_unlock();
        sigcap_json_print_framed(o);
        cJSON_Delete(o);
        return rc;
    }

    if (strcmp(argv[1], "capture") == 0) {
        uint32_t count = 4096;
        uint32_t rate_hz = 100000;
        uint32_t sclk_hz = 20000000;
        sigcap_capture_mode_t mode = SIGCAP_CAP_MODE_SPI_2SDO_LL;
        const char *fmt = "json";

        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) count = (uint32_t)strtoul(argv[++i], NULL, 10);
            else if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) rate_hz = (uint32_t)strtoul(argv[++i], NULL, 10);
            else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) sclk_hz = (uint32_t)(strtod(argv[++i], NULL) * 1e6);
            else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
                bool ok = false;
                mode = parse_mode_arg(argv[++i], &ok);
                if (!ok) {
                    cJSON *o = sigcap_json_error("bad_mode", "Use bb|spi1|dio|ll");
                    sigcap_json_print_framed(o);
                    cJSON_Delete(o);
                    return 1;
                }
            } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
                fmt = argv[++i];
            }
        }

        sigcap_capture_result_t res;
        uint32_t cap_id = 0;
        esp_err_t err = sigcap_state_capture(mode, count, rate_hz, sclk_hz, &res, &cap_id);
        if (err != ESP_OK) {
            cJSON *o = sigcap_json_error("capture_failed", esp_err_to_name(err));
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return 1;
        }
        if (strcmp(fmt, "b64") == 0) {
            sigcap_capture_export_b64(&res, s_cal);
        } else {
            cJSON *o = sigcap_json_capture_summary(&res, cap_id);
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
        }
        return 0;
    }

    if (strcmp(argv[1], "selftest") == 0) {
        if (!sigcap_state_lock(30000)) {
            cJSON *o = sigcap_json_error("busy", "ADC busy");
            sigcap_json_print_framed(o);
            cJSON_Delete(o);
            return 1;
        }
        sigcap_selftest_summary_t s = sigcap_selftest_run_all(s_adc_i, s_adc_v, s_cal);
        sigcap_state_unlock();
        cJSON *o = sigcap_json_selftest(&s);
        sigcap_json_print_framed(o);
        cJSON_Delete(o);
        return (s.failed == 0) ? 0 : 1;
    }

    cJSON *o = sigcap_json_error("unknown_cmd", argv[1]);
    sigcap_json_print_framed(o);
    cJSON_Delete(o);
    return 1;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc; (void)argv;
    printf("Rebooting ESP32-S3 (ADCs are NOT reset by SW reboot)...\n");
    fflush(stdout);
    esp_restart();
    return 0;
}

esp_err_t sigcap_cli_start(ads8681w_t *adc_i, ads8681w_t *adc_v, sigcap_cal_t *cal)
{
    s_adc_i = adc_i;
    s_adc_v = adc_v;
    s_cal   = cal;

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.prompt = "sigcap> ";
    repl_cfg.max_cmdline_length = 384;
    repl_cfg.task_stack_size = 8192;

    esp_console_dev_usb_serial_jtag_config_t hw_cfg = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    esp_err_t err = esp_console_new_repl_usb_serial_jtag(&hw_cfg, &repl_cfg, &repl);
    if (err != ESP_OK) {
        return err;
    }

    esp_console_register_help_command();

    const esp_console_cmd_t cmds[] = {
        {.command = "api",      .help = "Machine JSON API (WebSerial): status|telemetry|log|wifi|adc|cal|capture|selftest", .func = cmd_api},
        {.command = "info",     .help = "Print chip, flash, PSRAM, power mux, temp, cal, and Wi-Fi status",       .func = cmd_info},
        {.command = "memtest",  .help = "Run PSRAM integrity & bandwidth test [kib]",                             .func = cmd_memtest},
        {.command = "selftest", .help = "Run full automated REV A hardware bring-up test suite",                  .func = cmd_selftest},
        {.command = "bench",    .help = "Run throughput & skew benchmark ladder",                                 .func = cmd_bench},
        {.command = "adc",      .help = "ADC control: init|pins|regs|read|range|testpat",                         .func = cmd_adc},
        {.command = "capture",  .help = "Acquire block: [-n N] [-r Hz] [-m bb|spi1|dio|ll] [-s MHz] [-f summary|csv|b64]", .func = cmd_capture},
        {.command = "cal",      .help = "Calibration: show|zero|scale|reset",                                     .func = cmd_cal},
        {.command = "wifi",     .help = "Wi-Fi: status|scan|set|sta|ap|clear|off",                                .func = cmd_wifi},
        {.command = "reboot",   .help = "Software-reboot ESP32-S3",                                               .func = cmd_reboot},
    };

    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); ++i) {
        esp_console_cmd_register(&cmds[i]);
    }

    return esp_console_start_repl(repl);
}
