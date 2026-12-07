#ifndef _SWINX_MALLOC_H_
#define _SWINX_MALLOC_H_

/*
 * MSVC CRT <malloc.h> shim.
 *
 * WebKit's OS(WINDOWS) code paths (PageBlock.cpp, PageAllocation.h,
 * MachineStackMarker.cpp, FastMalloc.cpp) include <malloc.h> and use the
 * MSVC-only heap helpers.  On the swinx platform swinx/include comes first on
 * the include path, so this header provides the subset WebKit needs on top of
 * the C library exports that POSIX already has.
 */

#ifdef _WIN32

/* swinx built on a real Windows host: use the CRT header we would otherwise
 * shadow. */
#include_next <malloc.h>

#else /* !_WIN32 */

#if defined(__APPLE__)
#include <malloc/malloc.h>
#else
#include_next <malloc.h>
#endif

#include <string.h> //for memcpy

#ifdef __cplusplus
extern "C"
{
#endif

    /* MSVC: _msize/_aligned_msize return the usable size of an allocation. */
    static inline size_t _msize(void *ptr)
    {
#if defined(__APPLE__)
        return malloc_size(ptr);
#else
    return malloc_usable_size(ptr);
#endif
    }

    static inline size_t _aligned_msize(void *ptr, size_t alignment, size_t offset)
    {
        (void)alignment;
        (void)offset;
        return _msize(ptr);
    }

    static inline void *_aligned_malloc(size_t size, size_t alignment)
    {
        if (alignment == 0 || (alignment & (alignment - 1)) != 0)
            return NULL;
#if defined(__APPLE__)
        /* macOS 没有 memalign，等价接口是 posix_memalign。 */
        void *ptr = NULL;
        if (posix_memalign(&ptr, alignment, size) != 0)
            return NULL;
        return ptr;
#else
        return memalign(alignment, size);
#endif
    }

    static inline void _aligned_free(void *ptr)
    {
        free(ptr);
    }

    static inline void *_aligned_realloc(void *ptr, size_t size, size_t alignment)
    {
        void *p = _aligned_malloc(size, alignment);
        if (!p)
            return NULL;
        if (ptr)
        {
            size_t oldSize = _msize(ptr);
            memcpy(p, ptr, oldSize < size ? oldSize : size);
            _aligned_free(ptr);
        }
        return p;
    }

#ifdef __cplusplus
}
#endif

#endif /* _WIN32 */

#endif /* _SWINX_MALLOC_H_ */
