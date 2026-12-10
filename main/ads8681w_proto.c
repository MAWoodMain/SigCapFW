#include "ads8681w_proto.h"

uint16_t ads8681w_interleave_dual_sdo16(uint8_t sdo1_msb_first, uint8_t sdo0_msb_first)
{
    uint16_t out = 0;
    for (int i = 7; i >= 0; --i) {
        out = (uint16_t)((out << 1) | ((sdo1_msb_first >> i) & 1u));
        out = (uint16_t)((out << 1) | ((sdo0_msb_first >> i) & 1u));
    }
    return out;
}

uint16_t ads8681w_swap_dual_lanes16(uint16_t code)
{
    return (uint16_t)(((code & 0xAAAAu) >> 1) | ((code & 0x5555u) << 1));
}

static uint32_t parity_u32(uint32_t v)
{
    v ^= v >> 16;
    v ^= v >> 8;
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return v & 1u;
}

bool ads8681w_check_parity(uint32_t frame32, uint8_t flag_bits, bool *adc_ok, bool *frame_ok)
{
    if (flag_bits > 14u) {
        if (adc_ok) *adc_ok = false;
        if (frame_ok) *frame_ok = false;
        return false;
    }

    const uint32_t adc_bits = (frame32 >> 16) & 0xFFFFu;
    const uint8_t adc_par_pos = (uint8_t)(15u - flag_bits);
    const uint8_t frame_par_pos = (uint8_t)(14u - flag_bits);

    const uint32_t rx_adc_par = (frame32 >> adc_par_pos) & 1u;
    const uint32_t rx_frame_par = (frame32 >> frame_par_pos) & 1u;

    /* Even parity: count of 1s in data + parity bit is even => parity bit == popcount(data) & 1 */
    const uint32_t calc_adc_par = parity_u32(adc_bits);

    uint32_t flags_mask = (flag_bits == 0u) ? 0u : ((1u << flag_bits) - 1u);
    uint32_t flags_val = (frame32 >> (16u - flag_bits)) & flags_mask;
    const uint32_t calc_frame_par = parity_u32(adc_bits) ^ parity_u32(flags_val);

    bool a_ok = (rx_adc_par == calc_adc_par);
    bool f_ok = (rx_frame_par == calc_frame_par);
    if (adc_ok) *adc_ok = a_ok;
    if (frame_ok) *frame_ok = f_ok;
    return a_ok && f_ok;
}

double ads8681w_range_span_volts(uint8_t range_sel, double vref_v)
{
    switch (range_sel & 0x0Fu) {
        case ADS8681W_RANGE_BIP_3_00_VREF:  return 6.0   * vref_v;
        case ADS8681W_RANGE_BIP_2_50_VREF:  return 5.0   * vref_v;
        case ADS8681W_RANGE_BIP_1_50_VREF:  return 3.0   * vref_v;
        case ADS8681W_RANGE_BIP_1_25_VREF:  return 2.5   * vref_v;
        case ADS8681W_RANGE_BIP_0_625_VREF: return 1.25  * vref_v; /* 5.12 V at 4.096 V ref */
        case ADS8681W_RANGE_UNI_3_00_VREF:  return 3.0   * vref_v;
        case ADS8681W_RANGE_UNI_2_50_VREF:  return 2.5   * vref_v;
        case ADS8681W_RANGE_UNI_1_50_VREF:  return 1.5   * vref_v;
        case ADS8681W_RANGE_UNI_1_25_VREF:  return 1.25  * vref_v;
        default:                            return 0.0;
    }
}

double ads8681w_code_to_volts(uint16_t code, uint8_t range_sel, double vref_v)
{
    const double span = ads8681w_range_span_volts(range_sel, vref_v);
    const uint8_t sel = range_sel & 0x0Fu;
    if (sel <= ADS8681W_RANGE_BIP_0_625_VREF) {
        /* Bipolar: offset binary with 0x8000 = 0 V */
        const int32_t signed_counts = (int32_t)code - 32768;
        return ((double)signed_counts * span) / 65536.0;
    }
    /* Unipolar: straight binary 0x0000 = 0 V */
    return ((double)code * span) / 65536.0;
}

double sigcap_code_to_units(uint16_t code, double zero_code, double span_v,
                            double v_per_unit, double polarity)
{
    if (v_per_unit == 0.0) {
        return 0.0;
    }
    const double signal_v = (((double)code - zero_code) * span_v) / 65536.0;
    return polarity * (signal_v / v_per_unit);
}

const char *ads8681w_range_name(uint8_t range_sel)
{
    switch (range_sel & 0x0Fu) {
        case ADS8681W_RANGE_BIP_3_00_VREF:  return "+/-12.288V (3*VREF)";
        case ADS8681W_RANGE_BIP_2_50_VREF:  return "+/-10.240V (2.5*VREF)";
        case ADS8681W_RANGE_BIP_1_50_VREF:  return "+/-6.144V (1.5*VREF)";
        case ADS8681W_RANGE_BIP_1_25_VREF:  return "+/-5.120V (1.25*VREF)";
        case ADS8681W_RANGE_BIP_0_625_VREF: return "+/-2.560V (0.625*VREF)";
        case ADS8681W_RANGE_UNI_3_00_VREF:  return "0..12.288V (3*VREF)";
        case ADS8681W_RANGE_UNI_2_50_VREF:  return "0..10.240V (2.5*VREF)";
        case ADS8681W_RANGE_UNI_1_50_VREF:  return "0..6.144V (1.5*VREF)";
        case ADS8681W_RANGE_UNI_1_25_VREF:  return "0..5.120V (1.25*VREF)";
        default:                            return "UNKNOWN";
    }
}

uint32_t sigcap_crc32(uint32_t init_crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = ~init_crc;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)p[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}
