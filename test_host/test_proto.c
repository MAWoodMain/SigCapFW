#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../main/ads8681w_proto.h"
#include "../main/sigcap_board.h"

static void assert_near(double actual, double expected, double tol, const char *label)
{
    if (fabs(actual - expected) > tol) {
        fprintf(stderr, "FAIL %s: actual=%.9f expected=%.9f tol=%.9f\n",
                label, actual, expected, tol);
        assert(0);
    }
}

static void test_command_encoding(void)
{
    /* Examples from FIRMWARE-HANDOFF.md */
    assert(ads8681w_cmd_nop() == 0x00000000u);
    assert(ads8681w_cmd_write_hword(ADS8681W_REG_RANGE_SEL, 0x0004u) == 0xD0140004u);
    assert(ads8681w_cmd_read_hword(ADS8681W_REG_RANGE_SEL) == 0xC8140000u);

    /* HWORD commands ignore address LSB (0x05 -> 0x04) */
    assert(ads8681w_cmd_read_hword(0x05u) == 0xC8040000u);
    assert(ads8681w_cmd_write_hword(0x05u, 0x1234u) == 0xD0041234u);
    assert(ads8681w_cmd_clear_hword(0x0Cu, 0x0300u) == 0xC00C0300u);
    assert(ads8681w_cmd_set_hword(0x0Cu, 0x0300u) == 0xD80C0300u);

    /* Byte write MSB/LSB opcodes (SBASAY5A Table 6-5) */
    assert(ads8681w_cmd_write_msb(0x04u, 0x69u) == 0xD2046900u);
    assert(ads8681w_cmd_write_lsb(0x04u, 0x01u) == 0xD4040001u);

    /* Byte read preserves LSB */
    assert(ads8681w_cmd_read_byte(0x05u) == 0x48050000u);

    /* DEVICE_ADDR at 0x02 */
    assert(ads8681w_cmd_read_hword(ADS8681W_REG_DEVICE_ID_HI) == 0xC8020000u);
}

static void test_dual_sdo_unpack(void)
{
    /* SDO-1 = odd bits (15,13..1), SDO-0 = even bits (14,12..0) */
    assert(ads8681w_interleave_dual_sdo16(0x00u, 0x00u) == 0x0000u);
    assert(ads8681w_interleave_dual_sdo16(0xFFu, 0xFFu) == 0xFFFFu);
    assert(ads8681w_interleave_dual_sdo16(0xFFu, 0x00u) == 0xAAAAu);
    assert(ads8681w_interleave_dual_sdo16(0x00u, 0xFFu) == 0x5555u);
    assert(ads8681w_interleave_dual_sdo16(0xAAu, 0xAAu) == 0xCCCCu);
    assert(ads8681w_interleave_dual_sdo16(0x55u, 0x55u) == 0x3333u);

    /* Arbitrary 16-bit value round-trip: 0xA5C3 = 1010_0101_1100_0011 */
    /* Odd bits (15,13,11,9,7,5,3,1):  1,1,0,0,1,0,0,1 = 0xC9 */
    /* Even bits (14,12,10,8,6,4,2,0): 0,0,1,1,1,0,0,1 = 0x39 */
    assert(ads8681w_interleave_dual_sdo16(0xC9u, 0x39u) == 0xA5C3u);

    /* Lane swap test */
    assert(ads8681w_swap_dual_lanes16(0xAAAAu) == 0x5555u);
    assert(ads8681w_swap_dual_lanes16(0x5555u) == 0xAAAAu);
    assert(ads8681w_swap_dual_lanes16(0xCCCCu) == 0xCCCCu);
    assert(ads8681w_swap_dual_lanes16(0xA5C3u) == 0x5AC3u);

    /* ESP DIO big-endian unpack */
    uint8_t rx_be[2] = {0xA5u, 0xC3u};
    assert(ads8681w_decode_esp_dio16(rx_be) == 0xA5C3u);
}

static void test_parity_check(void)
{
    /* Frame with 0 flag bits: D[31:16]=0x8001 (2 ones -> even -> par=0), D[15]=0, D[14]=0 */
    bool a_ok = false, f_ok = false;
    assert(ads8681w_check_parity(0x80010000u, 0u, &a_ok, &f_ok) && a_ok && f_ok);

    /* D[31:16]=0x8000 (1 one -> odd -> par=1): D[15]=1, D[14]=1 */
    assert(ads8681w_check_parity(0x8000C000u, 0u, &a_ok, &f_ok) && a_ok && f_ok);

    /* Flip ADC parity bit -> must fail */
    assert(!ads8681w_check_parity(0x80004000u, 0u, &a_ok, &f_ok) && !a_ok && f_ok);

    /* 8 flag bits (DEV_ADDR=0x1 + RANGE=0x4 => 2 ones): ADC=0x8000 (1 one -> adc_par=1),
       ADC+flags = 3 ones -> frame_par=1. D[15:8]=0x14, D[7]=1, D[6]=1 => 0x800014C0 */
    assert(ads8681w_check_parity(0x800014C0u, 8u, &a_ok, &f_ok) && a_ok && f_ok);
}

static void test_unit_conversions(void)
{
    /* +/-2.56 V range: 0x0000 = -2.56 V, 0x8000 = 0.0 V, 0xFFFF = +2.559921875 V */
    assert_near(ads8681w_code_to_volts(0x0000u, ADS8681W_RANGE_BIP_0_625_VREF, 4.096), -2.56, 1e-12, "min_v");
    assert_near(ads8681w_code_to_volts(0x8000u, ADS8681W_RANGE_BIP_0_625_VREF, 4.096),  0.0,  1e-12, "zero_v");
    assert_near(ads8681w_code_to_volts(0xFFFFu, ADS8681W_RANGE_BIP_0_625_VREF, 4.096),  2.559921875, 1e-12, "max_v");

    /* Step size = 78.125 uV -> 1.913265 mA / count, 18.789 mV / count */
    double lsb_i = sigcap_code_to_units(0x8001u, 32768.0, 5.12, SIGCAP_I_NOMINAL_V_PER_A, 1.0);
    double lsb_v = sigcap_code_to_units(0x8001u, 32768.0, 5.12, SIGCAP_V_NOMINAL_V_PER_V, 1.0);
    assert_near(lsb_i, 0.0019132653, 1e-6, "lsb_current_A");
    assert_near(lsb_v, 0.0187890625, 1e-6, "lsb_voltage_V");

    /* Polarity inversion */
    double lsb_i_neg = sigcap_code_to_units(0x8001u, 32768.0, 5.12, SIGCAP_I_NOMINAL_V_PER_A, -1.0);
    assert_near(lsb_i_neg, -lsb_i, 1e-12, "polarity_neg");
}

static void test_crc32_and_framing(void)
{
    /* Standard CRC-32 check vector "123456789" -> 0xCBF43926 */
    const char *vec = "123456789";
    assert(sigcap_crc32(0u, vec, strlen(vec)) == 0xCBF43926u);

    /* Incremental CRC matches single-shot */
    uint32_t c = sigcap_crc32(0u, vec, 4);
    c = sigcap_crc32(c, vec + 4, 5);
    assert(c == 0xCBF43926u);

    /* Packed sizes */
    assert(sizeof(sigcap_sample_pair_t) == 4u);
    assert(sizeof(sigcap_bin_header_t) == 68u);
}

int main(void)
{
    test_command_encoding();
    test_dual_sdo_unpack();
    test_parity_check();
    test_unit_conversions();
    test_crc32_and_framing();
    printf("ALL HOST PROTOCOL TESTS PASSED!\n");
    return 0;
}
