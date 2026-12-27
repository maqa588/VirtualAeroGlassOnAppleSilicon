/* SPDX-License-Identifier: MIT
 * Minimal npt_workaround.h shim for standalone XP build.
 */
#ifndef _TR9_COMPAT_NPT_WORKAROUND_H
#define _TR9_COMPAT_NPT_WORKAROUND_H

#include <stdint.h>

#define NPT_WA_WIDEN_SCALAR_VS_INPUT_MASK       (1u << 0)
#define NPT_WA_LINEARIZE_NOPERSPECTIVE_PS_INPUT (1u << 1)

#ifdef __cplusplus
extern "C" {
#endif

static inline uint32_t npt_host_workaround_flags(void)
{
    return 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* _TR9_COMPAT_NPT_WORKAROUND_H */
