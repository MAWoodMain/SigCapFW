#include "sigcap_selftest.h"
#include "sigcap_board.h"
#include "sigcap_capture.h"
#include "sigcap_platform.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nvs.h"

static void record_result(sigcap_selftest_summary_t *s, const char *id, const char *desc,
                          bool ok, bool warn_only)
{
    s->total++;
    const char *tag;
    if (ok) {
        s->passed++;
        tag = "PASS";
    } else if (warn_only) {
        s->warned++;
        tag = "WARN";
    } else {
        s->failed++;
        tag = "FAIL";
    }
    printf("[%s] %-4s %s\n", tag, id, desc);
}

static bool test_adc_rvs_and_regs(ads8681w_t *dev, sigcap_selftest_summary_t *s, const char *prefix)
{
    char label[96];

    ads8681w_pin_state_t idle = ads8681w_read_pins(dev);
    printf("  %s (%s) idle pins (CS=1): RVS=%d SDO0=%d SDO1=%d\n",
           dev->cfg.name, dev->cfg.refdes, idle.rvs, idle.sdo0, idle.sdo1);

    /* Trigger NOP frame and verify RVS handshake */
    bool rvs_dropped = false;
    uint32_t conv_ns = 0;
    uint32_t rx_nop = 0;
    esp_err_t err = ads8681w_bb_transfer32(dev, ads8681w_cmd_nop(), &rx_nop, &rvs_dropped, &conv_ns);
    bool rvs_ok = (err == ESP_OK) && (idle.rvs == 1) && rvs_dropped && (conv_ns > 0 && conv_ns < 50000u);
    snprintf(label, sizeof(label), "%s (%s) RVS handshake (idle=%d drop=%d t_conv=%" PRIu32 " ns)",
             dev->cfg.name, dev->cfg.refdes, idle.rvs, rvs_dropped ? 1 : 0, conv_ns);
    record_result(s, prefix, label, rvs_ok, false);
    if (err != ESP_OK) {
        return false;
    }

    /* Reset known serial state first (in case ADC survived ESP-only reset in non-default mode) */
    ads8681w_write_reg16(dev, ADS8681W_REG_SDI_CTL,     ADS8681W_SDI_MODE_0);
    ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL,     ADS8681W_SDO_MODE_SPI);
    ads8681w_write_reg16(dev, ADS8681W_REG_DATAOUT_CTL, ADS8681W_DATA_VAL_CONV);

    ads8681w_regs_t regs;
    err = ads8681w_dump_regs(dev, &regs);
    if (err != ESP_OK) {
        snprintf(label, sizeof(label), "%s (%s) register dump failed (%s)",
                 dev->cfg.name, dev->cfg.refdes, esp_err_to_name(err));
        record_result(s, prefix, label, false, false);
        return false;
    }
    ads8681w_print_regs(dev, &regs);

    /* Check AVDD alarm bits inside ALARM_REG */
    bool avdd_ok = ((regs.alarm & (ADS8681W_ALARM_ACTIVE_VDD_L | ADS8681W_ALARM_ACTIVE_VDD_H)) == 0);
    snprintf(label, sizeof(label), "%s (%s) AVDD internal monitor (ALARM=0x%04X)",
             dev->cfg.name, dev->cfg.refdes, regs.alarm);
    record_result(s, prefix, label, avdd_ok, false);

    /* Non-trivial scratch write/readback on DEVICE_ID_HI (DEVICE_ADDR[3:0]) */
    uint16_t orig_id = regs.device_id_hi & 0x0Fu;
    uint16_t rb_a = 0, rb_5 = 0, rb_restore = 0;
    bool scratch_ok = true;
    if (ads8681w_write_reg16(dev, ADS8681W_REG_DEVICE_ID_HI, 0x000Au) != ESP_OK ||
        ads8681w_read_reg16(dev,  ADS8681W_REG_DEVICE_ID_HI, &rb_a)   != ESP_OK ||
        (rb_a & 0x0Fu) != 0x0Au) {
        scratch_ok = false;
    }
    if (ads8681w_write_reg16(dev, ADS8681W_REG_DEVICE_ID_HI, 0x0005u) != ESP_OK ||
        ads8681w_read_reg16(dev,  ADS8681W_REG_DEVICE_ID_HI, &rb_5)   != ESP_OK ||
        (rb_5 & 0x0Fu) != 0x05u) {
        scratch_ok = false;
    }
    uint16_t target_id = (orig_id != 0) ? orig_id : 0x0001u;
    if (ads8681w_write_reg16(dev, ADS8681W_REG_DEVICE_ID_HI, target_id) != ESP_OK ||
        ads8681w_read_reg16(dev,  ADS8681W_REG_DEVICE_ID_HI, &rb_restore) != ESP_OK ||
        (rb_restore & 0x0Fu) != target_id) {
        scratch_ok = false;
    }
    snprintf(label, sizeof(label), "%s (%s) reg scratch R/W (0xA->0x%X, 0x5->0x%X, restore->0x%X)",
             dev->cfg.name, dev->cfg.refdes, rb_a, rb_5, rb_restore);
    record_result(s, prefix, label, scratch_ok, false);

    /* Configure SigCap defaults and verify readback */
    err = ads8681w_configure_defaults(dev);
    snprintf(label, sizeof(label), "%s (%s) apply & verify REV A defaults (+/-2.56V, Mode 0)",
             dev->cfg.name, dev->cfg.refdes);
    record_result(s, prefix, label, err == ESP_OK, false);

    return rvs_ok && avdd_ok && scratch_ok && (err == ESP_OK);
}

static bool test_adc_sdo1_gpo(ads8681w_t *dev, sigcap_selftest_summary_t *s, const char *prefix)
{
    char label[96];

    /* Drive SDO-1 = 0 via GPO mode (SDO1_CONFIG=10b, GPO_VAL=0) */
    esp_err_t e1 = ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL, ADS8681W_SDO1_CFG_GPO);
    int lvl_lo = ads8681w_read_pins(dev).sdo1;

    /* Drive SDO-1 = 1 via GPO mode (SDO1_CONFIG=10b, GPO_VAL=1) */
    esp_err_t e2 = ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL,
                                        ADS8681W_SDO1_CFG_GPO | ADS8681W_SDO_GPO_VAL_BIT);
    int lvl_hi = ads8681w_read_pins(dev).sdo1;

    /* Restore SDO-1 to tri-state / single-SDO */
    esp_err_t e3 = ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL, ADS8681W_SDO_MODE_SPI);

    bool ok = (e1 == ESP_OK && e2 == ESP_OK && e3 == ESP_OK && lvl_lo == 0 && lvl_hi == 1);
    snprintf(label, sizeof(label), "%s (%s) SDO-1 continuity via GPO (GPIO%d: lo=%d hi=%d)",
             dev->cfg.name, dev->cfg.refdes, dev->cfg.gpio_sdo1, lvl_lo, lvl_hi);
    record_result(s, prefix, label, ok, false);
    return ok;
}

bool sigcap_selftest_adc_patterns(ads8681w_t *dev, bool verbose)
{
    if (!dev || !dev->initialized) return false;
    ads8681w_exit_spi(dev);

    const uint16_t modes[4] = {
        ADS8681W_DATA_VAL_ALL_ZEROS,
        ADS8681W_DATA_VAL_ALL_ONES,
        ADS8681W_DATA_VAL_ALT_0_1,
        ADS8681W_DATA_VAL_ALT_00_11,
    };
    const char *names[4] = {"ALL_0", "ALL_1", "ALT_0_1", "ALT_00_11"};

    uint16_t ref_1sdo[4] = {0};
    uint16_t got_2bb[4]  = {0};
    uint16_t got_spi1[4] = {0};
    uint16_t got_dio20[4] = {0};

    bool ok_1sdo  = true;
    bool ok_2bb   = true;
    bool ok_spi1  = true;
    bool ok_dio20 = true;

    /* 1. Single-SDO bit-bang baseline */
    ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL, ADS8681W_SDO_MODE_SPI);
    for (int i = 0; i < 4; ++i) {
        if (ads8681w_write_reg16(dev, ADS8681W_REG_DATAOUT_CTL, modes[i]) != ESP_OK) {
            ok_1sdo = false;
            continue;
        }
        uint16_t c1 = 0, c2 = 0;
        ads8681w_bb_read16_single(dev, &c1, NULL);
        ads8681w_bb_read16_single(dev, &c2, NULL);
        ref_1sdo[i] = c2;
        if (c1 != c2) ok_1sdo = false;
    }
    /* Validate expected pattern values */
    if (ref_1sdo[0] != 0x0000u) ok_1sdo = false;
    if (ref_1sdo[1] != 0xFFFFu) ok_1sdo = false;
    if (ref_1sdo[2] != 0xAAAAu && ref_1sdo[2] != 0x5555u) ok_1sdo = false;
    if (ref_1sdo[3] != 0xCCCCu && ref_1sdo[3] != 0x3333u) ok_1sdo = false;

    /* 2. Parity & appended flags test in single-SDO bit-bang */
    bool ok_parity = false;
    uint16_t flags_cfg = ADS8681W_DATAOUT_DEV_ADDR_INCL |
                         ADS8681W_DATAOUT_RANGE_INCL |
                         ADS8681W_DATAOUT_PAR_EN;
    if (ads8681w_write_reg16(dev, ADS8681W_REG_DATAOUT_CTL, flags_cfg) == ESP_OK) {
        uint32_t frame32 = 0;
        ads8681w_bb_transfer32(dev, ads8681w_cmd_nop(), &frame32, NULL, NULL);
        ads8681w_bb_transfer32(dev, ads8681w_cmd_nop(), &frame32, NULL, NULL);
        bool a_ok = false, f_ok = false;
        /* Appended flags = 4-bit DEV_ADDR + 4-bit RANGE = 8 bits before 2 parity bits */
        ok_parity = ads8681w_check_parity(frame32, 8u, &a_ok, &f_ok);
        uint8_t rx_range = (uint8_t)((frame32 >> 8) & 0x0Fu);
        if (rx_range != (dev->cached_range_reg & 0x0Fu)) {
            ok_parity = false;
        }
        if (verbose) {
            printf("  %s (%s) 32b flagged+parity frame=0x%08" PRIX32 " (range=0x%X adc_par=%d frm_par=%d)\n",
                   dev->cfg.name, dev->cfg.refdes, frame32, rx_range, a_ok ? 1 : 0, f_ok ? 1 : 0);
        }
    }
    ads8681w_write_reg16(dev, ADS8681W_REG_DATAOUT_CTL, ADS8681W_DATA_VAL_CONV);

    /* 3. Dual-SDO bit-bang verification */
    for (int i = 0; i < 4; ++i) {
        ads8681w_write_reg16(dev, ADS8681W_REG_DATAOUT_CTL, modes[i]);
        ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL,
                             ADS8681W_SDO1_CFG_DUAL_SDO | ADS8681W_SDO_MODE_SPI);
        uint16_t c1 = 0, c2 = 0;
        ads8681w_bb_read16_dual(dev, &c1, NULL);
        ads8681w_bb_read16_dual(dev, &c2, NULL);
        got_2bb[i] = c2;
        if (c1 != ref_1sdo[i] || c2 != ref_1sdo[i]) {
            ok_2bb = false;
        }
        ads8681w_write_reg16(dev, ADS8681W_REG_SDO_CTL, ADS8681W_SDO_MODE_SPI);
    }

    /* 4. Hardware SPI Single-SDO (10 MHz) verification */
    for (int i = 0; i < 4; ++i) {
        ads8681w_write_reg16(dev, ADS8681W_REG_DATAOUT_CTL, modes[i]);
        if (ads8681w_enter_spi_1sdo(dev, 10000000) == ESP_OK) {
            uint16_t c1 = 0, c2 = 0;
            ads8681w_spi_read16(dev, &c1, NULL);
            ads8681w_spi_read16(dev, &c2, NULL);
            got_spi1[i] = c2;
            if (c1 != ref_1sdo[i] || c2 != ref_1sdo[i]) ok_spi1 = false;
            ads8681w_exit_spi(dev);
        } else {
            ok_spi1 = false;
        }
    }

    /* 5. Hardware SPI Dual-SDO DIO (20 MHz) verification */
    for (int i = 0; i < 4; ++i) {
        ads8681w_write_reg16(dev, ADS8681W_REG_DATAOUT_CTL, modes[i]);
        if (ads8681w_enter_spi_2sdo_dio(dev, 20000000) == ESP_OK) {
            uint16_t c1 = 0, c2 = 0;
            ads8681w_spi_read16(dev, &c1, NULL);
            ads8681w_spi_read16(dev, &c2, NULL);
            got_dio20[i] = c2;
            if (c1 != ref_1sdo[i] || c2 != ref_1sdo[i]) {
                ok_dio20 = false;
                if (verbose && ads8681w_swap_dual_lanes16(c2) == ref_1sdo[i]) {
                    printf("  NOTE %s: %s DIO20 got 0x%04X which is lane-swapped ref 0x%04X!\n",
                           dev->cfg.name, names[i], c2, ref_1sdo[i]);
                }
            }
            ads8681w_exit_spi(dev);
        } else {
            ok_dio20 = false;
        }
    }

    /* Restore normal conversion mode and verify register readback survived SPI transitions */
    ads8681w_write_reg16(dev, ADS8681W_REG_DATAOUT_CTL, ADS8681W_DATA_VAL_CONV);
    uint16_t rb_dataout = 0xFFFFu;
    bool ok_restore = (ads8681w_read_reg16(dev, ADS8681W_REG_DATAOUT_CTL, &rb_dataout) == ESP_OK) &&
                      (rb_dataout == 0x0000u);

    if (verbose) {
        printf("  %s (%s) pattern matrix:\n", dev->cfg.name, dev->cfg.refdes);
        printf("    %-10s | 1SDO-BB | 2SDO-BB | SPI-1SDO | DIO-20MHz\n", "Pattern");
        for (int i = 0; i < 4; ++i) {
            printf("    %-10s | 0x%04X  | 0x%04X  | 0x%04X   | 0x%04X\n",
                   names[i], ref_1sdo[i], got_2bb[i], got_spi1[i], got_dio20[i]);
        }
        printf("    Status: 1SDO=%s PARITY=%s 2SDO-BB=%s SPI1=%s DIO20=%s RESTORE=%s\n",
               ok_1sdo ? "OK" : "FAIL",
               ok_parity ? "OK" : "FAIL",
               ok_2bb ? "OK" : "FAIL",
               ok_spi1 ? "OK" : "FAIL",
               ok_dio20 ? "OK" : "FAIL",
               ok_restore ? "OK" : "FAIL");
    }

    return ok_1sdo && ok_parity && ok_2bb && ok_spi1 && ok_dio20 && ok_restore;
}

void sigcap_selftest_run_benchmark(ads8681w_t *adc_i, ads8681w_t *adc_v, const sigcap_cal_t *cal)
{
    struct {
        const char           *label;
        sigcap_capture_mode_t mode;
        uint32_t              count;
        uint32_t              rate_hz;
        uint32_t              sclk_hz;
    } steps[] = {
        {"BB-1SDO  1 kSPS",    SIGCAP_CAP_MODE_BITBANG_1SDO, 512,   1000,   1000000},
        {"SPI-1SDO 10 kSPS",   SIGCAP_CAP_MODE_SPI_1SDO,     2048,  10000,  10000000},
        {"DIO-2SDO 50 kSPS",   SIGCAP_CAP_MODE_SPI_2SDO_DIO, 4096,  50000,  20000000},
        {"DIO-2SDO 100 kSPS",  SIGCAP_CAP_MODE_SPI_2SDO_DIO, 4096,  100000, 20000000},
        {"LL-2SDO  100 kSPS",  SIGCAP_CAP_MODE_SPI_2SDO_LL,  4096,  100000, 20000000},
        {"LL-2SDO  250 kSPS",  SIGCAP_CAP_MODE_SPI_2SDO_LL,  4096,  250000, 20000000},
        {"LL-2SDO  MAX @20M",  SIGCAP_CAP_MODE_SPI_2SDO_LL,  8192,  0,      20000000},
        {"LL-2SDO  MAX @26M",  SIGCAP_CAP_MODE_SPI_2SDO_LL,  8192,  0,      26666667},
    };

    printf("\nThroughput & Skew Benchmark Ladder:\n");
    printf("  %-18s | Req(Hz) | Ach(Hz) | Drop | Tmo | Min(ns) | Max(ns) | Skew(ns) | I_std | V_std\n", "Test");
    printf("  -------------------+---------+---------+------+-----+---------+---------+----------+-------+------\n");

    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        sigcap_capture_result_t r;
        esp_err_t err = sigcap_capture_run(adc_i, adc_v, cal, steps[i].mode,
                                           steps[i].count, steps[i].rate_hz, steps[i].sclk_hz, &r);
        if (err != ESP_OK) {
            printf("  %-18s | ERROR: %s\n", steps[i].label, esp_err_to_name(err));
            continue;
        }
        printf("  %-18s | %7" PRIu32 " | %7" PRIu32 " | %4" PRIu32 " | %3" PRIu32 " | %7" PRIu32 " | %7" PRIu32 " | %8" PRId32 " | %5.1f | %5.1f\n",
               steps[i].label,
               r.requested_rate_hz, r.achieved_rate_hz, r.dropped_samples, r.rvs_timeouts,
               r.min_period_ns, r.max_period_ns, r.iv_skew_ns,
               r.current.std_code, r.voltage.std_code);
    }
}

sigcap_selftest_summary_t sigcap_selftest_run_all(ads8681w_t *adc_i, ads8681w_t *adc_v,
                                                  const sigcap_cal_t *cal)
{
    sigcap_selftest_summary_t s = {0};
    char label[128];

    printf("\n================ SIGCAP REV A HARDWARE SELF-TEST ================\n");

    /* T1: Platform, Flash, PSRAM + memtest */
    sigcap_platform_info_t pinfo;
    sigcap_platform_get_info(&pinfo);
    sigcap_platform_print_info(&pinfo);

    bool flash_ok = (pinfo.flash_bytes == SIGCAP_EXPECTED_FLASH_BYTES);
    snprintf(label, sizeof(label), "Flash size %" PRIu32 " B (expected 4 MB), JEDEC 0x%06" PRIX32,
             pinfo.flash_bytes, pinfo.flash_jedec_id);
    record_result(&s, "T1a", label, flash_ok, false);

    bool psram_ok = pinfo.psram_init && (pinfo.psram_bytes == SIGCAP_EXPECTED_PSRAM_BYTES);
    snprintf(label, sizeof(label), "Quad PSRAM detected %u B (expected 2 MB)",
             (unsigned)pinfo.psram_bytes);
    record_result(&s, "T1b", label, psram_ok, false);

    sigcap_psram_test_result_t mres;
    esp_err_t merr = sigcap_platform_test_psram(512u * 1024u, &mres);
    snprintf(label, sizeof(label), "PSRAM 512 KiB memtest (errs=%" PRIu32 ", W=%.1f MB/s, R=%.1f MB/s)",
             mres.error_count, mres.write_mb_s, mres.read_mb_s);
    record_result(&s, "T1c", label, merr == ESP_OK && mres.passed, false);

    /* T2: Power mux & BOOT strap */
    snprintf(label, sizeof(label), "Power mux GPIO1=%d (%s), BOOT GPIO0=%d",
             pinfo.pwr_mux_st, pinfo.pwr_mux_st == 0 ? "USB VIN2" : "IRM VIN1",
             pinfo.boot_gpio_level);
    /* Expect USB power (0) during bench bring-up; warn if IRM selected */
    record_result(&s, "T2", label, pinfo.pwr_mux_st == 0 && pinfo.boot_gpio_level == 1, true);

    /* T3 & T4: ADC RVS, Register dump, AVDD alarm, scratch R/W, default config */
    bool i_regs_ok = test_adc_rvs_and_regs(adc_i, &s, "T3/4");
    bool v_regs_ok = test_adc_rvs_and_regs(adc_v, &s, "T3/4");

    /* T5: SDO-1 electrical connectivity via GPO mode */
    if (i_regs_ok) test_adc_sdo1_gpo(adc_i, &s, "T5");
    else record_result(&s, "T5", "Current (U7) SDO-1 GPO skipped (ADC not responding)", false, false);

    if (v_regs_ok) test_adc_sdo1_gpo(adc_v, &s, "T5");
    else record_result(&s, "T5", "Voltage (U8) SDO-1 GPO skipped (ADC not responding)", false, false);

    /* T6, T7, T8: Single-SDO + Parity + Dual-SDO BB + SPI 1-SDO + Dual-SDO DIO 20 MHz */
    if (i_regs_ok) {
        bool pat_i = sigcap_selftest_adc_patterns(adc_i, true);
        record_result(&s, "T6-8", "Current (U7) 1SDO/Parity/2SDO-BB/SPI1/DIO-20MHz patterns", pat_i, false);
    } else {
        record_result(&s, "T6-8", "Current (U7) patterns skipped", false, false);
    }
    if (v_regs_ok) {
        bool pat_v = sigcap_selftest_adc_patterns(adc_v, true);
        record_result(&s, "T6-8", "Voltage (U8) 1SDO/Parity/2SDO-BB/SPI1/DIO-20MHz patterns", pat_v, false);
    } else {
        record_result(&s, "T6-8", "Voltage (U8) patterns skipped", false, false);
    }

    /* T9: Idle analog capture @ 1 kSPS (1024 pairs) */
    if (i_regs_ok && v_regs_ok) {
        sigcap_capture_result_t cap;
        esp_err_t cerr = sigcap_capture_run(adc_i, adc_v, cal,
                                            SIGCAP_CAP_MODE_BITBANG_1SDO, 1024, 1000, 1000000, &cap);
        if (cerr == ESP_OK) {
            sigcap_capture_print_summary(&cap, cal);
            /* Uncalibrated zero-input offset budget: +/-50 mV generous sanity window at ADC input */
            bool i_idle_ok = (fabs(cap.current.mean_adc_mv) < 50.0) && (cap.rvs_timeouts == 0);
            bool v_idle_ok = (fabs(cap.voltage.mean_adc_mv) < 50.0) && (cap.rvs_timeouts == 0);
            snprintf(label, sizeof(label),
                     "Current (U7) idle near 0V: %.3f mV (%.4f A), noise %.1f uVrms (%.2f mArms)",
                     cap.current.mean_adc_mv, cap.current.mean_eng,
                     cap.current.rms_noise_uv, cap.current.ac_rms_eng * 1000.0);
            record_result(&s, "T9a", label, i_idle_ok, true);

            snprintf(label, sizeof(label),
                     "Voltage (U8) idle near 0V: %.3f mV (%.3f V), noise %.1f uVrms (%.1f mVrms)",
                     cap.voltage.mean_adc_mv, cap.voltage.mean_eng,
                     cap.voltage.rms_noise_uv, cap.voltage.ac_rms_eng * 1000.0);
            record_result(&s, "T9b", label, v_idle_ok, true);
        } else {
            snprintf(label, sizeof(label), "Idle capture failed: %s", esp_err_to_name(cerr));
            record_result(&s, "T9", label, false, false);
        }

        /* T10: Throughput & skew benchmark ladder */
        sigcap_selftest_run_benchmark(adc_i, adc_v, cal);
        record_result(&s, "T10", "Throughput & skew benchmark ladder completed", true, false);
    } else {
        record_result(&s, "T9", "Idle capture skipped (ADC init failed)", false, false);
        record_result(&s, "T10", "Throughput ladder skipped (ADC init failed)", false, false);
    }

    /* T11: NVS write/read/erase scratch check */
    bool nvs_ok = false;
    nvs_handle_t nh;
    if (nvs_open("sigcap_tst", NVS_READWRITE, &nh) == ESP_OK) {
        uint32_t magic = 0x51C4A001u, rb = 0;
        if (nvs_set_u32(nh, "probe", magic) == ESP_OK &&
            nvs_commit(nh) == ESP_OK &&
            nvs_get_u32(nh, "probe", &rb) == ESP_OK &&
            rb == magic) {
            nvs_erase_key(nh, "probe");
            nvs_commit(nh);
            nvs_ok = true;
        }
        nvs_close(nh);
    }
    record_result(&s, "T11", "NVS read/write/commit persistence check", nvs_ok, false);

    printf("================ SELF-TEST SUMMARY: %" PRIu32 "/%" PRIu32 " PASS, %" PRIu32 " WARN, %" PRIu32 " FAIL ================\n\n",
           s.passed, s.total, s.warned, s.failed);
    return s;
}
