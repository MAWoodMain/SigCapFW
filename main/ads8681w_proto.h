#pragma once

/**
 * @file ads8681w_proto.h
 * @brief Pure-C ADS8681W protocol encoding, decoding, unit conversion, and capture framing.
 *
 * Authoritative reference: TI ADS8681W datasheet Rev. A (SBASAY5A), Sections 6.4-7.1.
 * No ESP-IDF dependencies so this module can be unit-tested natively on the host.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Register map (byte addresses, 32-bit registers spaced by 4 bytes) */
#define ADS8681W_REG_DEVICE_ID          0x00u /* bits 15:0 reserved; bits 19:16 DEVICE_ADDR at 0x02 */
#define ADS8681W_REG_DEVICE_ID_HI       0x02u /* HWORD containing DEVICE_ADDR[3:0] (reset 0x0001) */
#define ADS8681W_REG_RST_PWRCTL         0x04u /* bits 15:8 WKEY (0x69 unlocks writes), bits 5:0 ctrl */
#define ADS8681W_REG_RST_PWRCTL_WKEY    0x05u /* byte address of WKEY */
#define ADS8681W_REG_SDI_CTL            0x08u /* bits 1:0 SDI_MODE[1:0] */
#define ADS8681W_REG_SDO_CTL            0x0Cu /* bits 12 GPO_VAL, 9:8 SDO1_CONFIG, 6 SSYNC_CLK, 1:0 SDO_MODE */
#define ADS8681W_REG_DATAOUT_CTL        0x10u /* output word flags and DATA_VAL[2:0] test patterns */
#define ADS8681W_REG_RANGE_SEL          0x14u /* bit 6 INTREF_DIS, bits 3:0 RANGE_SEL[3:0] */
#define ADS8681W_REG_ALARM              0x20u /* active and tripped VDD / input alarm flags */
#define ADS8681W_REG_ALARM_H_TH         0x24u /* high threshold + hysteresis */
#define ADS8681W_REG_ALARM_L_TH         0x28u /* low threshold */

/* SDI_CTL_REG (0x08) values */
#define ADS8681W_SDI_MODE_0             0x0000u /* CPOL=0, CPHA=0 */
#define ADS8681W_SDI_MODE_1             0x0001u /* CPOL=0, CPHA=1 */
#define ADS8681W_SDI_MODE_2             0x0002u /* CPOL=1, CPHA=0 */
#define ADS8681W_SDI_MODE_3             0x0003u /* CPOL=1, CPHA=1 */

/* SDO_CTL_REG (0x0C) fields */
#define ADS8681W_SDO_MODE_SPI           0x0000u /* SDO follows SDI_CTL_REG SPI mode */
#define ADS8681W_SDO1_CFG_TRISTATE      (0x0u << 8)
#define ADS8681W_SDO1_CFG_ALARM         (0x1u << 8)
#define ADS8681W_SDO1_CFG_GPO           (0x2u << 8)
#define ADS8681W_SDO1_CFG_DUAL_SDO      (0x3u << 8) /* 0x0300 */
#define ADS8681W_SDO_GPO_VAL_BIT        (1u << 12)  /* 0x1000 */

/* DATAOUT_CTL_REG (0x10) fields */
#define ADS8681W_DATAOUT_DEV_ADDR_INCL  (1u << 14)
#define ADS8681W_DATAOUT_VDD_AL_BOTH    (3u << 12)
#define ADS8681W_DATAOUT_IN_AL_BOTH     (3u << 10)
#define ADS8681W_DATAOUT_RANGE_INCL     (1u << 8)
#define ADS8681W_DATAOUT_PAR_EN         (1u << 3)

#define ADS8681W_DATA_VAL_CONV          0x0000u /* 0xxb: normal conversion data */
#define ADS8681W_DATA_VAL_ALL_ZEROS     0x0004u /* 100b: 0x0000 */
#define ADS8681W_DATA_VAL_ALL_ONES      0x0005u /* 101b: 0xFFFF */
#define ADS8681W_DATA_VAL_ALT_0_1       0x0006u /* 110b: alternating 0s and 1s */
#define ADS8681W_DATA_VAL_ALT_00_11     0x0007u /* 111b: alternating 00s and 11s */

/* RANGE_SEL_REG (0x14) fields */
#define ADS8681W_RANGE_INTREF_DIS       (1u << 6)
#define ADS8681W_RANGE_BIP_3_00_VREF    0x0000u /* +/-12.288 V (reset default) */
#define ADS8681W_RANGE_BIP_2_50_VREF    0x0001u /* +/-10.240 V */
#define ADS8681W_RANGE_BIP_1_50_VREF    0x0002u /* +/-6.144 V */
#define ADS8681W_RANGE_BIP_1_25_VREF    0x0003u /* +/-5.120 V */
#define ADS8681W_RANGE_BIP_0_625_VREF   0x0004u /* +/-2.560 V (SigCap REV A default) */
#define ADS8681W_RANGE_UNI_3_00_VREF    0x0008u /* 0..12.288 V */
#define ADS8681W_RANGE_UNI_2_50_VREF    0x0009u /* 0..10.240 V */
#define ADS8681W_RANGE_UNI_1_50_VREF    0x000Au /* 0..6.144 V */
#define ADS8681W_RANGE_UNI_1_25_VREF    0x000Bu /* 0..5.120 V */

/* RST_PWRCTL_REG (0x04) fields */
#define ADS8681W_RST_PWRCTL_WKEY_VAL    0x6900u /* WKEY=0x69 unlocks low byte writes */
#define ADS8681W_RST_PWRCTL_VDD_AL_DIS  (1u << 5)
#define ADS8681W_RST_PWRCTL_IN_AL_DIS   (1u << 4)
#define ADS8681W_RST_PWRCTL_RSTN_APP    (1u << 2)

/* ALARM_REG (0x20) fields */
#define ADS8681W_ALARM_ACTIVE_VDD_L     (1u << 15)
#define ADS8681W_ALARM_ACTIVE_VDD_H     (1u << 14)
#define ADS8681W_ALARM_ACTIVE_IN_L      (1u << 11)
#define ADS8681W_ALARM_ACTIVE_IN_H      (1u << 10)
#define ADS8681W_ALARM_TRP_VDD_L        (1u << 7)
#define ADS8681W_ALARM_TRP_VDD_H        (1u << 6)
#define ADS8681W_ALARM_TRP_IN_L         (1u << 5)
#define ADS8681W_ALARM_TRP_IN_H         (1u << 4)
#define ADS8681W_ALARM_OVW              (1u << 0)

/* 32-bit MSB-first command builders (SBASAY5A Table 6-5) */
static inline uint32_t ads8681w_cmd_nop(void)
{
    return 0x00000000u;
}

static inline uint32_t ads8681w_cmd_clear_hword(uint16_t addr, uint16_t mask)
{
    return 0xC0000000u | (((uint32_t)(addr & 0x1FEu)) << 16) | (uint32_t)mask;
}

static inline uint32_t ads8681w_cmd_read_hword(uint16_t addr)
{
    return 0xC8000000u | (((uint32_t)(addr & 0x1FEu)) << 16);
}

static inline uint32_t ads8681w_cmd_read_byte(uint16_t addr)
{
    return 0x48000000u | (((uint32_t)(addr & 0x1FFu)) << 16);
}

static inline uint32_t ads8681w_cmd_write_hword(uint16_t addr, uint16_t value)
{
    return 0xD0000000u | (((uint32_t)(addr & 0x1FEu)) << 16) | (uint32_t)value;
}

static inline uint32_t ads8681w_cmd_write_msb(uint16_t addr, uint8_t value_msb)
{
    return 0xD2000000u | (((uint32_t)(addr & 0x1FEu)) << 16) | ((uint32_t)value_msb << 8);
}

static inline uint32_t ads8681w_cmd_write_lsb(uint16_t addr, uint8_t value_lsb)
{
    return 0xD4000000u | (((uint32_t)(addr & 0x1FEu)) << 16) | (uint32_t)value_lsb;
}

static inline uint32_t ads8681w_cmd_set_hword(uint16_t addr, uint16_t mask)
{
    return 0xD8000000u | (((uint32_t)(addr & 0x1FEu)) << 16) | (uint32_t)mask;
}

/**
 * @brief Interleave 8 bits from SDO-1 (odd bits 15,13..1) and 8 bits from SDO-0 (even bits 14,12..0).
 */
uint16_t ads8681w_interleave_dual_sdo16(uint8_t sdo1_msb_first, uint8_t sdo0_msb_first);

/**
 * @brief Decode 2 big-endian bytes captured by ESP32-S3 SPI DIO (Q=SDO-1, D=SDO-0).
 */
static inline uint16_t ads8681w_decode_esp_dio16(const uint8_t rx_be[2])
{
    return (uint16_t)(((uint16_t)rx_be[0] << 8) | (uint16_t)rx_be[1]);
}

/**
 * @brief Swap adjacent bit pairs (bits 15<->14, 13<->12, ..., 1<->0) to test/correct lane swap.
 */
uint16_t ads8681w_swap_dual_lanes16(uint16_t code);

/**
 * @brief Check even parity bits for a 32-bit ADS8681W frame with PAR_EN=1.
 *
 * Per SBASAY5A Section 6.5.3 / Table 7-7:
 *  - ADC parity bit (second-to-last appended bit) = even parity of D[31:16].
 *  - Frame parity bit (last appended bit) = even parity of D[31:16] + appended flags (excluding ADC parity bit).
 *
 * @param frame32    Full 32-bit MSB-aligned output frame.
 * @param flag_bits  Total number of appended flag bits BEFORE the 2 parity bits (0..12).
 * @param adc_ok     Optional output: true if ADC output parity matches.
 * @param frame_ok   Optional output: true if entire frame parity matches.
 * @return true if both parity bits match.
 */
bool ads8681w_check_parity(uint32_t frame32, uint8_t flag_bits, bool *adc_ok, bool *frame_ok);

/**
 * @brief Convert unsigned 16-bit ADC code to ADC input voltage (V) for the given RANGE_SEL[3:0].
 *
 * Uses a signed intermediate for bipolar ranges (0x8000 -> 0.0 V).
 */
double ads8681w_code_to_volts(uint16_t code, uint8_t range_sel, double vref_v);

/**
 * @brief Convert unsigned 16-bit code to calibrated engineering units (A or V).
 *
 * Formula:
 *   signal_V = (code - zero_code) * (span_V / 65536.0)
 *   eng_val  = polarity * (signal_V / v_per_unit)
 */
double sigcap_code_to_units(uint16_t code, double zero_code, double span_v,
                            double v_per_unit, double polarity);

/**
 * @brief Return human-readable range string (e.g. "+/-2.56V") for RANGE_SEL[3:0].
 */
const char *ads8681w_range_name(uint8_t range_sel);

/**
 * @brief Return full-scale span in volts for RANGE_SEL[3:0] (e.g. 5.12 V for +/-2.56 V).
 */
double ads8681w_range_span_volts(uint8_t range_sel, double vref_v);

/* Framed binary capture export format (little-endian on wire) */
#define SIGCAP_BIN_MAGIC        0x50434753u /* "SGCP" in LE bytes */
#define SIGCAP_BIN_VERSION      1u
#define SIGCAP_STREAM_VERSION   2u          /* Continuous chunked binary stream prologue */
#define SIGCAP_STREAM_GAPS_VERSION 3u
#define SIGCAP_CHUNK_MAGIC      0x4B484353u /* "SCHK" in LE bytes */

typedef struct __attribute__((packed)) {
    uint32_t magic;        /* SIGCAP_CHUNK_MAGIC ("SCHK") */
    uint32_t seq;          /* Monotonic chunk sequence (1, 2, 3...) */
    uint16_t sample_count; /* Number of (I, V) uint16 pairs following */
    uint16_t dropped;      /* Missing pairs before payload, saturated at UINT16_MAX */
    uint32_t achieved_hz;  /* v2 delivery rate, v3 full missing-pair count */
} sigcap_stream_chunk_hdr_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;              /* SIGCAP_BIN_MAGIC */
    uint16_t header_bytes;       /* sizeof(sigcap_bin_header_t) */
    uint16_t format_version;     /* SIGCAP_BIN_VERSION */
    uint32_t sample_count;       /* Number of (I, V) sample pairs following header */
    uint32_t requested_rate_hz;  /* Requested sample rate per channel */
    uint32_t achieved_rate_hz;   /* Measured achieved sample rate per channel */
    uint32_t dropped_samples;    /* Overrun/timeout count */
    int32_t  iv_skew_ns;         /* Measured I->V conversion start skew (ns) */
    uint16_t i_range_reg;        /* Current ADC RANGE_SEL_REG value */
    uint16_t v_range_reg;        /* Voltage ADC RANGE_SEL_REG value */
    uint8_t  capture_mode;       /* 0=bitbang-1sdo, 1=spi-1sdo, 2=spi-2sdo-dio */
    uint8_t  flags;              /* Bit 0: cal_valid */
    uint16_t cal_version;        /* Calibration schema version */
    float    i_zero_code;        /* Calibration zero code (nominal 32768.0) */
    float    i_v_per_a;          /* V/A sensitivity (nominal 0.0408333) */
    float    i_polarity;         /* +1.0 or -1.0 */
    float    v_zero_code;        /* Calibration zero code (nominal 32768.0) */
    float    v_v_per_v;          /* V/V sensitivity (nominal 2/481) */
    float    v_polarity;         /* +1.0 or -1.0 */
    uint32_t payload_crc32;      /* IEEE 802.3 CRC-32 of payload bytes */
    uint32_t header_crc32;       /* IEEE 802.3 CRC-32 of header bytes before this field */
} sigcap_bin_header_t;

typedef struct __attribute__((packed)) {
    uint16_t current_code;
    uint16_t voltage_code;
} sigcap_sample_pair_t;

/**
 * @brief Standard IEEE 802.3 CRC-32.
 */
uint32_t sigcap_crc32(uint32_t init_crc, const void *data, size_t len);

#ifdef __cplusplus
}
#endif
