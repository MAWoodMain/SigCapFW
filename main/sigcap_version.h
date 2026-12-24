/**
 * @file sigcap_version.h
 * @brief Restrict OTA installs to strictly newer stable application versions.
 * @date 2026-12-24
 * @version 1.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** Compare two terminated decimal major.minor.patch strings using the HA release grammar.
 * @param candidate Version embedded in the incoming application.
 * @param running Version of the active application.
 * @return True only for a valid, strictly newer candidate.
 */
static inline bool sigcap_version_newer(const char *candidate, const char *running)
{
    const char *versions[] = {candidate, running};
    int order = 0;
    for (unsigned field = 0; field < 3; ++field)
    {
        uint32_t values[2] = {0, 0};
        for (unsigned i = 0; i < 2; ++i)
        {
            const char *start = versions[i];
            const char *p = start;
            while (*p >= '0' && *p <= '9')
            {
                if (p - start >= 7)
                {
                    return false;
                }
                values[i] = values[i] * 10U + (uint32_t)(*p - '0');
                ++p;
            }
            if (p == start || (*start == '0' && p - start > 1) || *p != (field < 2 ? '.' : '\0'))
            {
                return false;
            }
            versions[i] = p + 1;
        }
        if (order == 0)
        {
            order = (values[0] > values[1]) - (values[0] < values[1]);
        }
    }
    return order > 0;
}
