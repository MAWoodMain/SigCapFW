/**
 * @file test_gaps.c
 * @brief Exercise the same queue operations as the acquisition, drain and HTTP tasks.
 */
#include "sigcap_gaps.h"

#include <assert.h>
#include <stdio.h>

static void test_backlog(void)
{
    sigcap_gap_t input[4];
    sigcap_gap_t output[4];
    sigcap_gaps_t sram;
    sigcap_gaps_t psram;
    gaps_init(&sram, input, 4);
    gaps_init(&psram, output, 4);
    uint32_t pending = 0;
    uint32_t lost = 0;
    const uint32_t capacity = 262144;
    const uint32_t chunk = 800;
    /* Full PSRAM, then space for another chunk. No loss belongs to the old head. */
    assert(gaps_transfer(&sram, 0, 35, &psram, capacity, 0, &pending) == 0);
    assert(gaps_span(&psram, 0, chunk, &lost) == chunk && lost == 0);
    assert(gaps_transfer(&sram, 35, chunk, &psram, capacity, chunk, &pending) == chunk);
    for (uint32_t pos = chunk; pos < 261600; pos += chunk)
    {
        assert(gaps_span(&psram, pos, chunk, &lost) == chunk && lost == 0);
    }
    assert(gaps_span(&psram, 261600, chunk, &lost) == 544 && lost == 0);
    assert(gaps_span(&psram, capacity, chunk, &lost) == chunk && lost == 35);
    assert(gaps_span(&psram, capacity + chunk, chunk, &lost) == chunk && lost == 0);
}

static void test_combined_losses(void)
{
    sigcap_gap_t input[4];
    sigcap_gap_t output[4];
    sigcap_gaps_t sram;
    sigcap_gaps_t psram;
    gaps_init(&sram, input, 4);
    gaps_init(&psram, output, 4);
    uint32_t pending = 0;
    uint32_t lost = 0;
    /* Start near cursor wrap. The last gap lies in the discarded suffix. */
    assert(gaps_publish(&sram, UINT32_MAX, 3));
    assert(gaps_publish(&sram, 0, 7));
    assert(gaps_publish(&sram, 3, 70000));
    assert(gaps_transfer(&sram, UINT32_MAX - 1, 8, &psram, UINT32_MAX - 1, 4, &pending) == 4);
    assert(pending == 70004);
    assert(gaps_publish(&sram, 6, 1));
    assert(gaps_transfer(&sram, 6, 10, &psram, 2, 10, &pending) == 10);
    assert(gaps_span(&psram, UINT32_MAX - 1, 10, &lost) == 1 && lost == 0);
    assert(gaps_span(&psram, UINT32_MAX, 10, &lost) == 1 && lost == 3);
    assert(gaps_span(&psram, 0, 2, &lost) == 2 && lost == 7);
    assert(gaps_span(&psram, 2, 10, &lost) == 10 && lost == 70005);
}

static void test_metadata_pressure(void)
{
    sigcap_gap_t input[2];
    sigcap_gap_t output[1];
    sigcap_gaps_t sram;
    sigcap_gaps_t psram;
    gaps_init(&sram, input, 2);
    gaps_init(&psram, output, 1);
    atomic_store(&psram.head, UINT32_MAX);
    atomic_store(&psram.tail, UINT32_MAX);
    uint32_t pending = 0;
    uint32_t lost = 0;
    assert(gaps_publish(&sram, 0, 1));
    assert(gaps_publish(&sram, 1, 2));
    assert(gaps_transfer(&sram, 0, 5, &psram, 0, 5, &pending) == 1);
    assert(gaps_span(&psram, 0, 1, &lost) == 1 && lost == 1);
    assert(gaps_transfer(&sram, 5, 1, &psram, 1, 1, &pending) == 1);
    assert(gaps_span(&psram, 1, 1, &lost) == 1 && lost == 6);
    assert(gaps_add(UINT32_MAX, 1) == UINT32_MAX);
}

int main(void)
{
    test_backlog();
    test_combined_losses();
    test_metadata_pressure();
    puts("Gap boundary tests passed");
    return 0;
}
