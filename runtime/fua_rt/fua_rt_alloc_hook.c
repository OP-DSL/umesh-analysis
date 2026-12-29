/*===-- fua_rt_alloc_hook.c - Optional LD_PRELOAD heap interval tracker ---===*\
 *
 * Usage (optional, enhances slice/WORK-pool aliasing detection):
 *   LD_PRELOAD=/path/to/staged/fua_rt/libfua_rt_preload.so ./my_cfd_app ...
 *
 * Tracks heap allocations >= 1024 bytes via dlsym(RTLD_NEXT) and forwards
 * intervals [base, base + size) into libfua_rt when linked into the binary.
 *
 * With FUA_RT_OWNERSHIP=1, allocations of a page or more get pages of their
 * own, and buffers passed to read/write calls are announced to libfua_rt.
 *
\*===----------------------------------------------------------------------===*/

#define _GNU_SOURCE

#include <dlfcn.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/uio.h>

extern void fua_rt_track_alloc(uintptr_t ptr, uint64_t bytes)
    __attribute__((weak));
extern void fua_rt_track_free(uintptr_t ptr) __attribute__((weak));
extern void fua_rt_own_touch(const void *buf, uint64_t bytes, int32_t write)
    __attribute__((weak));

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

#define FUA_PAGE 4096

/* Pages of its own for this allocation? */
static int isolate(size_t size) {
  static int on = -1;
  if (size < FUA_PAGE)
    return 0;
  if (on < 0) {
    const char *e = getenv("FUA_RT_OWNERSHIP");
    on = e && strcmp(e, "1") == 0 && fua_rt_own_touch != NULL;
  }
  return on && real_posix_memalign;
}

static void *alloc_pages(size_t size) {
  void *p = NULL;
  size_t whole = (size + FUA_PAGE - 1) & ~(size_t)(FUA_PAGE - 1);
  return real_posix_memalign(&p, FUA_PAGE, whole) == 0 ? p : NULL;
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
  void *p = isolate(size) ? alloc_pages(size)
            : real_malloc ? real_malloc(size)
                          : NULL;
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
  uint64_t total = (uint64_t)nmemb * (uint64_t)size;
  int own = (nmemb == 0 || total / nmemb == size) && isolate(total);
  void *p = own ? alloc_pages(total)
            : real_calloc ? real_calloc(nmemb, size)
                          : NULL;
  if (own && p)
    memset(p, 0, total);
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
  void *p;
  if (isolate(size)) {
    p = alloc_pages(size);
    if (p && ptr) {
      size_t old = malloc_usable_size(ptr);
      memcpy(p, ptr, old < size ? old : size);
      real_free(ptr);
    }
  } else {
    p = real_realloc ? real_realloc(ptr, size) : NULL;
  }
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

/* The kernel reports EFAULT for a protected buffer; it does not trap. */
static void announce(const void *buf, size_t n, int write) {
  if (fua_rt_own_touch && !tl_in_hook)
    fua_rt_own_touch(buf, n, write);
}

#define REAL(name)                                                             \
  static __typeof__(&name) real = NULL;                                        \
  if (!real)                                                                   \
  real = (__typeof__(&name))dlsym(RTLD_NEXT, #name)

ssize_t write(int fd, const void *buf, size_t n);
ssize_t read(int fd, void *buf, size_t n);
ssize_t pwrite(int fd, const void *buf, size_t n, off_t off);
ssize_t pread(int fd, void *buf, size_t n, off_t off);

ssize_t write(int fd, const void *buf, size_t n) {
  REAL(write);
  announce(buf, n, 0);
  return real(fd, buf, n);
}

ssize_t read(int fd, void *buf, size_t n) {
  REAL(read);
  announce(buf, n, 1);
  return real(fd, buf, n);
}

ssize_t pwrite(int fd, const void *buf, size_t n, off_t off) {
  REAL(pwrite);
  announce(buf, n, 0);
  return real(fd, buf, n, off);
}

ssize_t pread(int fd, void *buf, size_t n, off_t off) {
  REAL(pread);
  announce(buf, n, 1);
  return real(fd, buf, n, off);
}

ssize_t writev(int fd, const struct iovec *v, int cnt) {
  REAL(writev);
  for (int i = 0; i < cnt; ++i)
    announce(v[i].iov_base, v[i].iov_len, 0);
  return real(fd, v, cnt);
}

ssize_t readv(int fd, const struct iovec *v, int cnt) {
  REAL(readv);
  for (int i = 0; i < cnt; ++i)
    announce(v[i].iov_base, v[i].iov_len, 1);
  return real(fd, v, cnt);
}

size_t fwrite(const void *buf, size_t size, size_t n, FILE *f) {
  REAL(fwrite);
  announce(buf, size * n, 0);
  return real(buf, size, n, f);
}

size_t fread(void *buf, size_t size, size_t n, FILE *f) {
  REAL(fread);
  announce(buf, size * n, 1);
  return real(buf, size, n, f);
}
