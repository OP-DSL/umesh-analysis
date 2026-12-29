/*===-- fua_rt.h - Portable runtime profiler for umesh-analysis ---*- C -*-===*\
 *
 * Zero-dependency, thread-safe, MPI-aware runtime library linked into an
 * instrumented copy of a Fortran codebase compiled with the user's native
 * compiler (ifort/ifx, Cray ftn, gfortran, flang).
 *
\*===----------------------------------------------------------------------===*/

#ifndef FUA_RT_H
#define FUA_RT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  int32_t slot;
  const char *local_expr;
  const char *target_name;
  const char *target_key;
  int32_t is_map;
  int32_t writes; /* the loop may write it */
} fua_rt_arg_meta_t;

typedef struct {
  int32_t loop_idx;
  const char *loop_id;
  const char *enclosing_func;
  const char *rel_path;
  int32_t source_line;
  int32_t num_args;
  const fua_rt_arg_meta_t *args;
  int32_t device;   /* would run on the device after conversion */
  int32_t unhooked; /* arrays it is known to access without reporting them */
} fua_rt_loop_meta_t;

typedef struct {
  int32_t proc_idx;
  const char *sym_name;
  const char *display_name;
  const char *rel_path;
  int32_t source_line;
} fua_rt_proc_meta_t;

/* Generated per instrumented project in fua_rt_table.c (weak defaults in fua_rt.c). */
extern const int32_t fua_rt_num_loops;
extern const fua_rt_loop_meta_t fua_rt_loop_table[];
extern const int32_t fua_rt_num_procs;
extern const fua_rt_proc_meta_t fua_rt_proc_table[];
extern const char *const fua_rt_project_name;

/* Fortran-callable hooks (via ISO_C_BINDING in fua_rt_mod.f90). */
void fua_rt_loop_enter(int32_t loop_idx, int64_t lb, int64_t ub, int64_t step);
void fua_rt_loop_exit(int32_t loop_idx);
void fua_rt_record_arg(int32_t loop_idx, int32_t slot, uintptr_t base_addr,
                       int64_t total_elems, int32_t elem_bytes, int32_t rank,
                       const int64_t *dims);
void fua_rt_proc_enter(int32_t proc_idx);
void fua_rt_proc_exit(int32_t proc_idx);

/* One-shot integer map array probing (runs at most once per (loop_idx, slot)). */
int32_t fua_rt_should_probe_map(int32_t loop_idx, int32_t slot);
void fua_rt_probe_map_begin(int32_t loop_idx, int32_t slot, int32_t rank,
                            int64_t total_elems);
void fua_rt_probe_map_chunk_i64(const int64_t *vals, int32_t nvals);
void fua_rt_probe_map_end(int32_t loop_idx, int32_t slot);

/* Optional heap allocation tracker hooks (invoked by libfua_rt_preload.so). */
void fua_rt_track_alloc(uintptr_t ptr, uint64_t bytes);
void fua_rt_track_free(uintptr_t ptr);

/* Ownership rehearsal: declare that a buffer is about to be read or written by
 * something that would fail on protected pages instead of trapping. */
void fua_rt_own_touch(const void *buf, uint64_t bytes, int32_t write);

/* Force immediate dump (also invoked automatically at process exit). */
void fua_rt_dump_now(void);

#ifdef __cplusplus
}
#endif

#endif /* FUA_RT_H */
