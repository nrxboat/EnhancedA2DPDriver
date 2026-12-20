/*=============================================================================
 * unistd.h — intentionally empty MSVC stub for building vendored libldac.
 *
 * src/ldacBT_internal.h does `#include <unistd.h>`, which does not exist on
 * Windows. Nothing from it is actually used: grepping ldacBT.c,
 * ldacBT_internal.c and ldacBT_internal.h for the usual POSIX symbols
 * (read, write, open, close, usleep, sleep, ssize_t, ...) finds zero uses.
 * The include is vestigial, copied in from portable C practice.
 *
 * An empty header is therefore the correct stub rather than a convenience one:
 * it cannot mask a missing declaration, because no declaration is relied on.
 * If a future libldac update starts using something from unistd.h, this stub
 * will produce a compile error at the point of use instead of silently
 * succeeding — which is the behaviour we want.
 *
 * This file lives outside the vendored tree so that libldac remains
 * byte-identical to upstream and its Apache-2.0 provenance stays auditable.
 *===========================================================================*/

#ifndef ALT_A2DP_SHIM_UNISTD_H
#define ALT_A2DP_SHIM_UNISTD_H

/* intentionally empty - see the comment above */

#endif /* ALT_A2DP_SHIM_UNISTD_H */
