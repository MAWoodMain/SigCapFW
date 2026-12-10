#include "sigcap_cli.h"
#include "sigcap_board.h"
#include "sigcap_capture.h"
#include "sigcap_platform.h"
#include "sigcap_selftest.h"
#include "sigcap_wifi.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_console.h"
#include "esp_log.h"
#include "esp_system.h"

static ads8681w_t   *s_adc_i = NULL;
static ads8681w_t   *s_adc_v = NULL;
static sigcap_cal_t *s_cal   = NULL;

static int cmd_info(int argc, char **argv)
{
    (void)argc; (void)argv;
    sigcap_platform_info_t info;
    sigcap_platform_get_info(&info);
    sigcap_platform_print_info(&info);
    sigcap_cal_print(s_cal);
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
    sigcap_selftest_summary_t s = sigcap_selftest_run_all(s_adc_i, s_adc_v, s_cal);
    return (s.failed == 0) ? 0 : 1;
}

static int cmd_bench(int argc, char **argv)
{
    (void)argc; (void)argv;
    sigcap_selftest_run_benchmark(s_adc_i, s_adc_v, s_cal);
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

    if (strcmp(argv[1], "init") == 0) {
        esp_err_t ei = ads8681w_configure_defaults(s_adc_i);
        esp_err_t ev = ads8681w_configure_defaults(s_adc_v);
        printf("Current (U7) init: %s\n", esp_err_to_name(ei));
        printf("Voltage (U8) init: %s\n", esp_err_to_name(ev));
        return (ei == ESP_OK && ev == ESP_OK) ? 0 : 1;
    }

    if (strcmp(argv[1], "pins") == 0) {
        ads8681w_pin_state_t pi = ads8681w_read_pins(s_adc_i);
        ads8681w_pin_state_t pv = ads8681w_read_pins(s_adc_v);
        printf("Current (U7): RVS(G%d)=%d SDO0(G%d)=%d SDO1(G%d)=%d\n",
               s_adc_i->cfg.gpio_rvs, pi.rvs, s_adc_i->cfg.gpio_sdo0, pi.sdo0, s_adc_i->cfg.gpio_sdo1, pi.sdo1);
        printf("Voltage (U8): RVS(G%d)=%d SDO0(G%d)=%d SDO1(G%d)=%d\n",
               s_adc_v->cfg.gpio_rvs, pv.rvs, s_adc_v->cfg.gpio_sdo0, pv.sdo0, s_adc_v->cfg.gpio_sdo1, pv.sdo1);
        return 0;
    }

    if (strcmp(argv[1], "regs") == 0) {
        const char *which = (argc >= 3) ? argv[2] : "both";
        int rc = 0;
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
        return rc;
    }

    if (strcmp(argv[1], "read") == 0) {
        int n = (argc >= 3) ? atoi(argv[2]) : 5;
        if (n < 1) n = 1;
        if (n > 100) n = 100;
        const double i_span = ads8681w_range_span_volts((uint8_t)s_adc_i->cached_range_reg, SIGCAP_ADC_VREF_V);
        const double v_span = ads8681w_range_span_volts((uint8_t)s_adc_v->cached_range_reg, SIGCAP_ADC_VREF_V);

        /* Discard 1 stale frame before displaying fresh conversions */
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
                return 1;
            }
            double iv_mv = ads8681w_code_to_volts(ci, (uint8_t)s_adc_i->cached_range_reg, SIGCAP_ADC_VREF_V) * 1000.0;
            double vv_mv = ads8681w_code_to_volts(cv, (uint8_t)s_adc_v->cached_range_reg, SIGCAP_ADC_VREF_V) * 1000.0;
            double ia = sigcap_code_to_units(ci, s_cal->i_zero_code, i_span, s_cal->i_v_per_a, s_cal->i_polarity);
            double vv = sigcap_code_to_units(cv, s_cal->v_zero_code, v_span, s_cal->v_v_per_v, s_cal->v_polarity);
            printf("  %2d | %5u (0x%04X) %+8.3f %+8.4f | %5u (0x%04X) %+8.3f %+8.3f | I:%" PRIu32 " V:%" PRIu32 "\n",
                   k, ci, ci, iv_mv, ia, cv, cv, vv_mv, vv, ti, tv);
        }
        return 0;
    }

    if (strcmp(argv[1], "range") == 0 && argc >= 4) {
        const char *which = argv[2];
        uint16_t val = (uint16_t)strtoul(argv[3], NULL, 0);
        int rc = 0;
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
        return rc;
    }

    if (strcmp(argv[1], "testpat") == 0) {
        const char *which = (argc >= 3) ? argv[2] : "both";
        bool ok = true;
        if (strcmp(which, "i") == 0 || strcmp(which, "both") == 0) {
            ok = sigcap_selftest_adc_patterns(s_adc_i, true) && ok;
        }
        if (strcmp(which, "v") == 0 || strcmp(which, "both") == 0) {
            ok = sigcap_selftest_adc_patterns(s_adc_v, true) && ok;
        }
        return ok ? 0 : 1;
    }

    printf("Unknown adc subcommand '%s'\n", argv[1]);
    return 1;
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
            const char *m = argv[++i];
            if (strcmp(m, "bb") == 0)        mode = SIGCAP_CAP_MODE_BITBANG_1SDO;
            else if (strcmp(m, "spi1") == 0) mode = SIGCAP_CAP_MODE_SPI_1SDO;
            else if (strcmp(m, "dio") == 0)  mode = SIGCAP_CAP_MODE_SPI_2SDO_DIO;
            else if (strcmp(m, "ll") == 0)   mode = SIGCAP_CAP_MODE_SPI_2SDO_LL;
            else {
                printf("Unknown mode '%s' (use bb, spi1, dio, ll)\n", m);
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
    esp_err_t err = sigcap_capture_run(s_adc_i, s_adc_v, s_cal, mode, count, rate_hz, sclk_hz, &res);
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
    if (strcmp(argv[1], "reset") == 0) {
        sigcap_cal_erase();
        sigcap_cal_set_nominal(s_cal);
        printf("Calibration reset to nominal REV A defaults.\n");
        sigcap_cal_print(s_cal);
        return 0;
    }
    if (strcmp(argv[1], "zero") == 0) {
        sigcap_capture_result_t res;
        esp_err_t err = sigcap_capture_run(s_adc_i, s_adc_v, s_cal,
                                           SIGCAP_CAP_MODE_BITBANG_1SDO, 1024, 1000, 1000000, &res);
        if (err != ESP_OK) {
            printf("Zero capture failed: %s\n", esp_err_to_name(err));
            return 1;
        }
        const char *which = (argc >= 3) ? argv[2] : "both";
        if (strcmp(which, "i") == 0 || strcmp(which, "both") == 0) {
            s_cal->i_zero_code = res.current.mean_code;
        }
        if (strcmp(which, "v") == 0 || strcmp(which, "both") == 0) {
            s_cal->v_zero_code = res.voltage.mean_code;
        }
        s_cal->valid = true;
        err = sigcap_cal_save(s_cal);
        printf("Zero calibration saved (%s).\n", esp_err_to_name(err));
        sigcap_cal_print(s_cal);
        return (err == ESP_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "scale") == 0 && argc >= 4) {
        const char *which = argv[2];
        double ref_val = strtod(argv[3], NULL);
        if (ref_val <= 0.0) {
            printf("Reference RMS value must be > 0\n");
            return 1;
        }
        sigcap_capture_result_t res;
        esp_err_t err = sigcap_capture_run(s_adc_i, s_adc_v, s_cal,
                                           SIGCAP_CAP_MODE_SPI_2SDO_DIO, 4096, 10000, 20000000, &res);
        if (err != ESP_OK) {
            printf("Scale capture failed: %s\n", esp_err_to_name(err));
            return 1;
        }
        if (strcmp(which, "i") == 0) {
            double adc_v_rms = res.current.rms_noise_uv * 1e-6;
            s_cal->i_v_per_a = adc_v_rms / ref_val;
        } else if (strcmp(which, "v") == 0) {
            double adc_v_rms = res.voltage.rms_noise_uv * 1e-6;
            s_cal->v_v_per_v = adc_v_rms / ref_val;
        } else {
            printf("Specify channel 'i' or 'v'\n");
            return 1;
        }
        s_cal->valid = true;
        err = sigcap_cal_save(s_cal);
        printf("Scale calibration saved (%s).\n", esp_err_to_name(err));
        sigcap_cal_print(s_cal);
        return (err == ESP_OK) ? 0 : 1;
    }

    printf("Usage: cal show | cal zero [i|v|both] | cal scale <i|v> <ref_rms> | cal reset\n");
    return 1;
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage: wifi scan | wifi ap [ssid] [pass] | wifi sta <ssid> [pass] | wifi off\n");
        return 1;
    }
    if (strcmp(argv[1], "scan") == 0) {
        esp_err_t err = sigcap_wifi_scan_once();
        return (err == ESP_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "ap") == 0) {
        const char *ssid = (argc >= 3) ? argv[2] : "SigCap-REV-A";
        const char *pass = (argc >= 4) ? argv[3] : NULL;
        return (sigcap_wifi_start_ap(ssid, pass) == ESP_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "sta") == 0 && argc >= 3) {
        const char *ssid = argv[2];
        const char *pass = (argc >= 4) ? argv[3] : NULL;
        return (sigcap_wifi_start_sta(ssid, pass) == ESP_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "off") == 0) {
        sigcap_wifi_stop();
        printf("Wi-Fi stopped.\n");
        return 0;
    }
    printf("Unknown wifi subcommand '%s'\n", argv[1]);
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
    repl_cfg.max_cmdline_length = 256;
    repl_cfg.task_stack_size = 8192;

    esp_console_dev_usb_serial_jtag_config_t hw_cfg = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    esp_err_t err = esp_console_new_repl_usb_serial_jtag(&hw_cfg, &repl_cfg, &repl);
    if (err != ESP_OK) {
        return err;
    }

    esp_console_register_help_command();

    const esp_console_cmd_t cmds[] = {
        {.command = "info",     .help = "Print chip, flash, PSRAM, power mux, temp, and cal status", .func = cmd_info},
        {.command = "memtest",  .help = "Run PSRAM integrity & bandwidth test [kib]",                .func = cmd_memtest},
        {.command = "selftest", .help = "Run full automated REV A hardware bring-up test suite",     .func = cmd_selftest},
        {.command = "bench",    .help = "Run throughput & skew benchmark ladder",                    .func = cmd_bench},
        {.command = "adc",      .help = "ADC control: init|pins|regs|read|range|testpat",            .func = cmd_adc},
        {.command = "capture",  .help = "Acquire block: [-n N] [-r Hz] [-m bb|spi1|dio|ll] [-s MHz] [-f summary|csv|b64]", .func = cmd_capture},
        {.command = "cal",      .help = "Calibration: show|zero|scale|reset",                        .func = cmd_cal},
        {.command = "wifi",     .help = "On-demand Wi-Fi: scan|ap|sta|off (OFF by default at boot)", .func = cmd_wifi},
        {.command = "reboot",   .help = "Software-reboot ESP32-S3",                                  .func = cmd_reboot},
    };

    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); ++i) {
        esp_console_cmd_register(&cmds[i]);
    }

    return esp_console_start_repl(repl);
}
