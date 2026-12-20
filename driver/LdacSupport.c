/*=============================================================================
 * LdacSupport.c — kernel-mode memory/CRT glue for the vendored libldac.
 *
 * libldac (Sony, Apache-2.0, vendored byte-identical under
 * third_party/libldac) is written against the C library: it allocates its
 * handles with malloc/calloc/free, and the MSVC headers expand its memcpy_s /
 * memmove_s copies into an inline bounds check that references _errno and
 * _invalid_parameter_noinfo.  A kernel driver has neither, so the driver
 * supplies them here instead of patching the vendored code:
 *
 *   malloc/calloc/free   ExAllocatePool2(POOL_FLAG_NON_PAGED, ...) — zeroed,
 *                        non-paged, tagged.  Allocations happen at init/close
 *                        on the pump thread (PASSIVE_LEVEL); the encode path
 *                        does not allocate.
 *   _errno               the bounds check writes an errno value only when a
 *                        libldac memcpy_s argument check fails (it never should);
 *                        a plain int is enough — nothing reads it.
 *   _invalid_parameter_noinfo  the second half of that same failure branch;
 *                        an empty stub.  These checks are unreachable with the
 *                        library's internally-consistent copy lengths.
 *
 * sqrt/fabs/abs/_fltused come from libcntpr.lib, already on the link line.
 *===========================================================================*/

#include <ntddk.h>
#include <stddef.h>

/* 'lD2A' — distinct from the driver's EAD_POOLTAG ('pD2A'). */
#define EAD_LDAC_POOLTAG     'lD2A'

void * __cdecl malloc(size_t Size)
{
    if (Size == 0) {
        Size = 1;
    }
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, Size, EAD_LDAC_POOLTAG);
}

void * __cdecl calloc(size_t Count, size_t Size)
{
    size_t total;

    /* Overflow-safe element count product; the zero-fill comes for free from
     * ExAllocatePool2's default (no POOL_FLAG_UNINITIALIZED). */
    if (Size != 0 && Count > ((size_t)-1) / Size) {
        return NULL;
    }
    total = Count * Size;
    if (total == 0) {
        total = 1;
    }
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, total, EAD_LDAC_POOLTAG);
}

void __cdecl free(void *Block)
{
    if (Block != NULL) {
        ExFreePoolWithTag(Block, EAD_LDAC_POOLTAG);
    }
}

int * __cdecl _errno(void)
{
    static int error;
    return &error;
}

void __cdecl _invalid_parameter_noinfo(void)
{
    /* Unreachable for libldac's calls; see the file header. */
}
