/*=============================================================================
 * msvc_compat.h — MSVC shim for building the vendored AOSP libldac sources.
 *
 * libldac uses two GCC/Clang extension attributes that MSVC does not implement.
 * Rather than patching vendored third-party code — which would make the
 * Apache-2.0 provenance harder to audit — force-include this shim with /FI.
 *
 * Only constructs actually present in the sources are handled. Verified by
 * grepping src/ and abr/src/ for the usual GCC-isms:
 *
 *   __attribute__  : 2 uses, both `((unused))`   -> handled
 *   __typeof__     : 0
 *   restrict       : 0
 *   __builtin_     : 0
 *   __extension__  : 0
 *   typeof         : 0
 *   statement exprs: 0
 *
 * Re-grep before assuming this list is still complete after any libldac update.
 *===========================================================================*/

#ifndef ALT_A2DP_MSVC_COMPAT_H
#define ALT_A2DP_MSVC_COMPAT_H

#if defined(_MSC_VER)

/* `__attribute__((unused)) AB *p_ab` — a "may be unused" hint. MSVC needs no
 * equivalent; expanding to nothing preserves the declaration exactly. */
#ifndef __attribute__
#define __attribute__(x)
#endif

/* __func__ is C99 and MSVC has supported it since VS2015, but in C mode it
 * historically only warned under /Wall. Map it explicitly so behaviour does not
 * depend on the toolset version. */
#if !defined(__func__) && defined(_MSC_VER)
#define __func__ __FUNCTION__
#endif

#endif /* _MSC_VER */
#endif /* ALT_A2DP_MSVC_COMPAT_H */
