/*===-- fua_rt_alloc_hook.c - Optional LD_PRELOAD heap interval tracker ---===*\
 *
 * Usage (optional, enhances slice/WORK-pool aliasing detection):
 *   LD_PRELOAD=/path/to/staged/fua_rt/libfua_rt_preload.so ./my_cfd_app ...
 *
 * Tracks heap allocations >= 1024 bytes via dlsym(RTLD_NEXT) and forwards
 * intervals [base, base + size) into libfua_rt when linked into the binary.
 *
\*===----------------------------------------------------------------------===*/

#define _GNU_SOURCE

#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>

extern void fua_rt_track_alloc(uintptr_t ptr, uint64_t bytes)
    __attribute__((weak));
extern void fua_rt_track_free(uintptr_t ptr) __attribute__((weak));

static void *(*real_malloc)(size_t) = NULL;
static void *(*real_calloc)(size_t, size_t) = NULL;
static void *(*real_realloc)(void *, size_t) = NULL;
static void (*real_free)(void *) = NULL;
static int (*real_posix_memalign)(void **, size_t, size_t) = NULL;

static __thread int tl_in_hook = 0;

/* Tiny bootstrap buffer used only while dlsym itself calls calloc. */
static unsigned char g_boot_buf[16384];
static size_t g_boot_pos = 0;

static void resolve_reals(void) {
  if (!real_malloc)
    real_malloc = (void *(*)(size_t))dlsym(RTLD_NEXT, "malloc");
  if (!real_calloc)
    real_calloc = (void *(*)(size_t, size_t))dlsym(RTLD_NEXT, "calloc");
  if (!real_realloc)
    real_realloc = (void *(*)(void *, size_t))dlsym(RTLD_NEXT, "realloc");
  if (!real_free)
    real_free = (void (*)(void *))dlsym(RTLD_NEXT, "free");
  if (!real_posix_memalign)
    real_posix_memalign =
        (int (*)(void **, size_t, size_t))dlsym(RTLD_NEXT, "posix_memalign");
}

void *malloc(size_t size) {
  if (tl_in_hook) {
    if (!real_malloc)
      return NULL;
    return real_malloc(size);
  }
  tl_in_hook = 1;
  if (!real_malloc)
    resolve_reals();
  void *p = real_malloc ? real_malloc(size) : NULL;
  if (p && size >= 1024 && fua_rt_track_alloc)
    fua_rt_track_alloc((uintptr_t)p, (uint64_t)size);
  tl_in_hook = 0;
  return p;
}

void *calloc(size_t nmemb, size_t size) {
  if (!real_calloc) {
    if (tl_in_hook) {
      size_t total = nmemb * size;
      total = (total + 15U) & ~15U;
      if (g_boot_pos + total <= sizeof(g_boot_buf)) {
        void *p = g_boot_buf + g_boot_pos;
        g_boot_pos += total;
        return p;
      }
      return NULL;
    }
    tl_in_hook = 1;
    resolve_reals();
    tl_in_hook = 0;
  }
  if (tl_in_hook)
    return real_calloc ? real_calloc(nmemb, size) : NULL;
  tl_in_hook = 1;
  void *p = real_calloc ? real_calloc(nmemb, size) : NULL;
  uint64_t total = (uint64_t)nmemb * (uint64_t)size;
  if (p && total >= 1024 && fua_rt_track_alloc)
    fua_rt_track_alloc((uintptr_t)p, total);
  tl_in_hook = 0;
  return p;
}

void *realloc(void *ptr, size_t size) {
  if (tl_in_hook)
    return real_realloc ? real_realloc(ptr, size) : NULL;
  tl_in_hook = 1;
  if (!real_realloc)
    resolve_reals();
  if (ptr && fua_rt_track_free)
    fua_rt_track_free((uintptr_t)ptr);
  void *p = real_realloc ? real_realloc(ptr, size) : NULL;
  if (p && size >= 1024 && fua_rt_track_alloc)
    fua_rt_track_alloc((uintptr_t)p, (uint64_t)size);
  tl_in_hook = 0;
  return p;
}

int posix_memalign(void **memptr, size_t alignment, size_t size) {
  if (tl_in_hook)
    return real_posix_memalign ? real_posix_memalign(memptr, alignment, size)
                               : -1;
  tl_in_hook = 1;
  if (!real_posix_memalign)
    resolve_reals();
  int rc = real_posix_memalign ? real_posix_memalign(memptr, alignment, size)
                               : -1;
  if (rc == 0 && memptr && *memptr && size >= 1024 && fua_rt_track_alloc)
    fua_rt_track_alloc((uintptr_t)(*memptr), (uint64_t)size);
  tl_in_hook = 0;
  return rc;
}

void free(void *ptr) {
  if (!ptr)
    return;
  if ((unsigned char *)ptr >= g_boot_buf &&
      (unsigned char *)ptr < g_boot_buf + sizeof(g_boot_buf))
    return;
  if (tl_in_hook) {
    if (real_free)
      real_free(ptr);
    return;
  }
  tl_in_hook = 1;
  if (!real_free)
    resolve_reals();
  if (fua_rt_track_free)
    fua_rt_track_free((uintptr_t)ptr);
  if (real_free)
    real_free(ptr);
  tl_in_hook = 0;
}
