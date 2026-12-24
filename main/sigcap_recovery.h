/**
 * @file sigcap_recovery.h
 * @brief Resource lifetime and reconnection policy for SigCap.
 * @date 2026-12-24
 * @version 1.0
 */
#ifndef SIGCAP_RECOVERY_H
#define SIGCAP_RECOVERY_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Check the workers that may still reference a stream context.
 * @param sampler_done True after the sampler's last access.
 * @param drain_started True if the drain task was created.
 * @param drain_done True after the drainer's last access.
 * @return True when the caller can reclaim the context.
 */
static inline bool stream_can_release(bool sampler_done, bool drain_started, bool drain_done)
{
    return sampler_done && (!drain_started || drain_done);
}

/** @brief Compute a bounded delay without an unbounded shift.
 * @param failures Consecutive failed station attempts, starting at one.
 * @return Seconds to wait until the next attempt.
 */
static inline uint32_t wifi_retry_seconds(unsigned failures)
{
    if (failures >= 7u)
    {
        return 60u;
    }
    return failures == 0u ? 1u : 1u << (failures - 1u);
}

#endif
