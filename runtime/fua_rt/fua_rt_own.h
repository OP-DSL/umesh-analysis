/* Internal interface of fua_rt.c to fua_rt_own.c and fua_rt_trace.c. */
#ifndef FUA_RT_OWN_H
#define FUA_RT_OWN_H

#include <stdint.h>

#define FUA_OWN_MIN_BYTES 4096

extern int fua_own_on;
void fua_own_init(void);
void fua_own_alloc(uintptr_t p, uint64_t bytes);
void fua_own_free(uintptr_t p);
void fua_own_loop_begin(int32_t loop, int32_t depth);
void fua_own_loop_end(int32_t depth);
void fua_own_arg(int32_t loop, int32_t slot, uintptr_t addr, uint64_t bytes);
void fua_own_dump(const char *profile_path);

/* Provided by fua_rt.c: innermost procedure and loop now executing, or -1. */
void fua_own_region(int32_t *proc, int32_t *loop);

extern int fua_trace_on;
void fua_trace_init(const char *profile_path);
void fua_trace_arg(int32_t loop, int32_t slot, int32_t depth, uintptr_t addr,
                   int64_t elems, int32_t elem_bytes);
void fua_trace_end(int32_t loop, int32_t depth);
void fua_trace_close(void);

#endif
