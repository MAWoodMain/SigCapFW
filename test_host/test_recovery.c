/**
 * @file test_recovery.c
 * @brief Exercise startup and shutdown ownership and station retry limits.
 * @date 2026-12-24
 * @version 1.0
 */
#include "sigcap_recovery.h"
#include "sigcap_version.h"

#include <assert.h>
#include <limits.h>

int main(void)
{
    assert(!stream_can_release(false, false, false));
    assert(stream_can_release(true, false, false));
    assert(!stream_can_release(false, true, true));
    assert(!stream_can_release(true, true, false));
    assert(!stream_can_release(false, true, false));
    assert(stream_can_release(true, true, true));

    const unsigned expected[] = {1, 1, 2, 4, 8, 16, 32, 60, 60};
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i)
    {
        assert(wifi_retry_seconds(i) == expected[i]);
    }
    assert(wifi_retry_seconds(UINT_MAX) == 60);
    assert(sigcap_version_newer("0.10.0", "0.9.8"));
    assert(sigcap_version_newer("1.0.0", "0.9.9"));
    assert(!sigcap_version_newer("0.8.1", "0.8.1"));
    assert(!sigcap_version_newer("0.7.3", "0.8.1"));
    assert(!sigcap_version_newer("1.0.0-rc", "0.8.1"));
    assert(!sigcap_version_newer("1.00.0", "0.8.1"));
    assert(!sigcap_version_newer("1.0", "0.8.1"));
    assert(!sigcap_version_newer("10000000.0.0", "0.8.1"));
    return 0;
}
