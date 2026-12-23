/**
 * @file sigcap_gaps.h
 * @brief Sparse loss boundaries for the two single-producer, single-consumer stream rings.
 */
#ifndef SIGCAP_GAPS_H
#define SIGCAP_GAPS_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    uint32_t position;
    uint32_t lost;
} sigcap_gap_t;

typedef struct
{
    sigcap_gap_t *entries;
    uint32_t mask;
    atomic_uint_least32_t head;
    atomic_uint_least32_t tail;
} sigcap_gaps_t;

/** Initialise before starting either task. Storage must hold a power of two entries. */
static inline void gaps_init(sigcap_gaps_t *queue, sigcap_gap_t *entries, uint32_t capacity)
{
    queue->entries = entries;
    queue->mask = capacity - 1u;
    atomic_init(&queue->head, 0u);
    atomic_init(&queue->tail, 0u);
}

/* An exceptionally long outage must never wrap to a false zero. */
static inline __attribute__((always_inline)) uint32_t gaps_add(uint32_t a, uint32_t b)
{
    return b > UINT32_MAX - a ? UINT32_MAX : a + b;
}

/* Always inline into the IRAM acquisition loop. A full queue applies backpressure:
 * never publish a sample whose preceding gap cannot be represented. */
static inline __attribute__((always_inline)) bool gaps_publish(sigcap_gaps_t *queue, uint32_t position, uint32_t lost)
{
    const uint32_t head = atomic_load_explicit(&queue->head, memory_order_relaxed);
    const uint32_t tail = atomic_load_explicit(&queue->tail, memory_order_acquire);
    if (head - tail > queue->mask)
    {
        return false;
    }
    sigcap_gap_t *entry = &queue->entries[head & queue->mask];
    entry->position = position;
    entry->lost = lost;
    atomic_store_explicit(&queue->head, head + 1u, memory_order_release);
    return true;
}

/* Called only after acquiring the sample write cursor. Producers publish metadata
 * first, so a future boundary may already be visible. Unsigned distances remain
 * valid across both sample and queue counter wrap. */
static inline uint32_t gaps_span(sigcap_gaps_t *queue, uint32_t start, uint32_t count, uint32_t *lost)
{
    uint32_t tail = atomic_load_explicit(&queue->tail, memory_order_relaxed);
    const uint32_t head = atomic_load_explicit(&queue->head, memory_order_acquire);
    *lost = 0;
    if (tail != head && queue->entries[tail & queue->mask].position == start)
    {
        *lost = queue->entries[tail & queue->mask].lost;
        ++tail;
        atomic_store_explicit(&queue->tail, tail, memory_order_release);
    }
    if (tail != head)
    {
        const uint32_t distance = queue->entries[tail & queue->mask].position - start;
        if (distance < count)
        {
            return distance;
        }
    }
    return count;
}

/* Map accepted SRAM positions into PSRAM positions. Losses within the rejected
 * suffix, including upstream holes, travel with the next retained pair. */
static inline uint32_t gaps_transfer(sigcap_gaps_t *source, uint32_t read_pos, uint32_t available, sigcap_gaps_t *dest,
                                     uint32_t write_pos, uint32_t space, uint32_t *pending)
{
    uint32_t accepted = 0;
    uint32_t offset = 0;
    while (offset < available)
    {
        uint32_t lost = 0;
        const uint32_t span = gaps_span(source, read_pos + offset, available - offset, &lost);
        *pending = gaps_add(*pending, lost);
        if (space && *pending)
        {
            if (gaps_publish(dest, write_pos + accepted, *pending))
            {
                *pending = 0;
            }
            else
            {
                space = 0;
            }
        }
        const uint32_t take = span < space ? span : space;
        accepted += take;
        space -= take;
        *pending = gaps_add(*pending, span - take);
        offset += span;
    }
    return accepted;
}

#endif
