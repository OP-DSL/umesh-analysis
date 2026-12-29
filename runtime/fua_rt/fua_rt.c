/*===-- fua_rt.c - Portable in-memory runtime aggregator for FUA ----------===*\
 *
 * Aggregates loop execution counts, wall times, (lb, ub, step) bounds,
 * call-stack contexts, observed array base addresses & shapes, optional
 * one-shot map value probes, and optional LD_PRELOAD heap regions in memory.
 *
 * Performs ZERO I/O during execution; dumps a single compact JSON file on
 * process exit (rank 0 only under MPI unless FUA_RT_ALL_RANKS=1), and also
 * installs async-signal-safe handlers for SIGINT (Ctrl+C), SIGTERM (Slurm
 * cancellation/timeout), and SIGUSR1 (live snapshot without terminating).
 *
 * Environment variables:
 *   FUA_RT_OUT=<path>        Output file (.json) or directory (default: ".")
 *   FUA_RT_ALL_RANKS=1       Write per-rank JSON files instead of rank 0 only
 *   FUA_RT_SAMPLE_MAPS=0     Disable one-shot integer map value probing
 *   FUA_RT_NO_SIGNALS=1      Do not install SIGINT/SIGTERM/SIGUSR1 handlers
 *   FUA_RT_DISABLE=1         Disable all recording at runtime (kill-switch)
 *
\*===----------------------------------------------------------------------===*/

#define _POSIX_C_SOURCE 200809L

#include "fua_rt.h"
#include "fua_rt_own.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FUA_MAX_BOUNDS 16
#define FUA_MAX_CTXS 16
#define FUA_MAX_CTX_DEPTH 6
#define FUA_MAX_ARGS 32
#define FUA_MAX_ARG_OBS 16
#define FUA_MAX_DIMS 8
#define FUA_PROC_STACK_MAX 256
#define FUA_LOOP_STACK_MAX 128
#define FUA_MAX_EDGES_PER_PROC 32
#define FUA_ALLOC_TABLE_CAP 65536
#define FUA_PERM_BITSET_MAX 16000000LL

typedef struct {
  int64_t lb;
  int64_t ub;
  int64_t step;
  int64_t trip;
  uint64_t count;
} fua_bound_obs_t;

typedef struct {
  uint64_t hash;
  int32_t depth;
  int32_t procs[FUA_MAX_CTX_DEPTH];
  uint64_t invocations;
  uint64_t wall_ns;
} fua_ctx_obs_t;

typedef struct {
  uintptr_t addr;
  int64_t total_elems;
  int32_t elem_bytes;
  int32_t rank;
  int64_t dims[FUA_MAX_DIMS];
  uint64_t count;
  /* Matched allocation interval from LD_PRELOAD tracker (0 if unmatched). */
  uint64_t alloc_id;
  uintptr_t alloc_base;
  uint64_t alloc_bytes;
  uint64_t alloc_offset;
} fua_arg_obs_t;

typedef struct {
  int32_t probed; /* 0 = unprobed, 1 = claimed/done */
  int32_t valid;
  int32_t rank;
  int64_t count;
  int64_t min_val;
  int64_t max_val;
  int32_t has_negative;
  int32_t has_zero;
  int32_t all_unique;     /* 1 if 1D map values have no duplicates */
  int32_t is_permutation; /* 1 if 1D bijection onto 1..count */
} fua_map_probe_t;

typedef struct {
  int32_t num_obs;
  int32_t obs_overflow;
  fua_arg_obs_t obs[FUA_MAX_ARG_OBS];
  fua_map_probe_t map_probe;
} fua_arg_slot_t;

#define FUA_CSR_MAX_VALUES 8
#define FUA_CSR_MAX_SAMPLES 7 /* invocations 1, 2, 4, ..., 64 */

typedef struct {
  int32_t samples;
  double max_sym_diff;  /* max |a(i,k) - a(k,i)| / max(|.|,|.|) */
  double max_anti_diff; /* max |a(i,k) + a(k,i)| / max(|.|,|.|) */
} fua_csr_value_t;

typedef struct {
  int32_t samples;
  int64_t rows, entries, min_row, max_row;
  int64_t diagonal;   /* entries (i,i) */
  int64_t external;   /* column outside the iterated rows, e.g. halo */
  int64_t duplicates; /* repeated column within a row */
  int64_t unpaired;   /* (i,k) present, (k,i) absent */
  fua_csr_value_t values[FUA_CSR_MAX_VALUES];
} fua_csr_probe_t;

typedef struct {
  uint64_t invocations;
  uint64_t total_iters;
  int64_t min_trip;
  int64_t max_trip;
  uint64_t wall_ns;
  uint64_t self_ns; /* wall_ns minus instrumented loops/procs nested inside */
  int32_t num_bounds;
  int32_t bounds_overflow;
  fua_bound_obs_t bounds[FUA_MAX_BOUNDS];
  int32_t num_ctxs;
  int32_t ctxs_overflow;
  fua_ctx_obs_t ctxs[FUA_MAX_CTXS];
  fua_arg_slot_t args[FUA_MAX_ARGS];
  fua_csr_probe_t *csr;
} fua_loop_stat_t;

typedef struct {
  int32_t callee_idx;
  uint64_t count;
} fua_edge_stat_t;

typedef struct {
  uint64_t invocations;
  uint64_t wall_ns;
  uint64_t self_ns; /* time outside instrumented loops and callees */
  uint64_t missed_exits; /* frames found open after the procedure returned */
  int32_t num_edges;
  fua_edge_stat_t edges[FUA_MAX_EDGES_PER_PROC];
} fua_proc_stat_t;

typedef struct {
  uintptr_t base;
  uint64_t bytes;
  uint64_t alloc_id;
  int32_t live;
} fua_alloc_rec_t;

typedef struct {
  int32_t loop_idx;
  uint64_t start_ns;
  uint64_t child_ns;
  int32_t ctx_slot;
} fua_loop_frame_t;

typedef struct {
  int32_t proc_idx;
  uint64_t start_ns;
  uint64_t child_ns;
  int32_t loop_depth_at_entry;
} fua_proc_frame_t;

typedef struct {
  int32_t active;
  int32_t loop_idx;
  int32_t slot;
  int32_t rank;
  int64_t expected_elems;
  int64_t seen;
  int64_t min_val;
  int64_t max_val;
  int32_t has_negative;
  int32_t has_zero;
  int32_t duplicate_found;
  int32_t bitset_disabled;
  int64_t bitset_cap;
  uint8_t *bitset;
} fua_probe_accum_t;

/* Global state */
static pthread_once_t g_init_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_initialized = 0;
static volatile int g_disabled = 0;
static int g_sample_maps = 1;
static int g_all_ranks = 0;
static int g_install_signals = 1;
static volatile int g_dumped = 0;
static int g_mpi_rank = 0;
static uint64_t g_prog_start_ns = 0;
static char g_out_path[1024];
static char g_out_tmp_path[1040];

/* Signal-handling state (async-signal-safe) */
static struct sigaction g_prev_sigint;
static struct sigaction g_prev_sigterm;
static int g_have_prev_sigint = 0;
static int g_have_prev_sigterm = 0;
static volatile sig_atomic_t g_in_signal_handler = 0;
static volatile int g_pending_sig = 0;
static volatile int g_pending_usr1 = 0;
static volatile int g_signals_checked_post_init = 0;

static fua_loop_stat_t *g_loops = NULL;
static int32_t g_loops_cap = 0;
static fua_proc_stat_t *g_procs = NULL;
static int32_t g_procs_cap = 0;

static fua_alloc_rec_t *g_allocs = NULL;
static uint32_t g_alloc_count = 0;
static uint64_t g_next_alloc_id = 1;

/* Thread-local shadow stacks, lock ownership flag & probe accumulator */
static __thread fua_loop_frame_t tl_loop_stack[FUA_LOOP_STACK_MAX];
static __thread int32_t tl_loop_depth = 0;
static __thread fua_proc_frame_t tl_proc_stack[FUA_PROC_STACK_MAX];
static __thread int32_t tl_proc_depth = 0;
static __thread fua_probe_accum_t tl_probe;
static __thread volatile sig_atomic_t tl_holds_lock = 0;

static void fua_rt_dump_locked(int interrupted_sig, int allow_repeat);
static void fua_restore_and_reraise(int sig);
static void fua_install_signal_handlers(void);

static inline void fua_lock(void) {
  tl_holds_lock = 1;
  __atomic_signal_fence(__ATOMIC_SEQ_CST);
  pthread_mutex_lock(&g_lock);
}

static inline void fua_unlock(void) {
  pthread_mutex_unlock(&g_lock);
  __atomic_signal_fence(__ATOMIC_SEQ_CST);
  tl_holds_lock = 0;
  int usr1 = __atomic_exchange_n(&g_pending_usr1, 0, __ATOMIC_ACQ_REL);
  if (usr1 != 0 && g_initialized && !g_disabled) {
    tl_holds_lock = 1;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    pthread_mutex_lock(&g_lock);
    fua_rt_dump_locked(0, /*allow_repeat=*/1);
    pthread_mutex_unlock(&g_lock);
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    tl_holds_lock = 0;
  }
  int sig = __atomic_exchange_n(&g_pending_sig, 0, __ATOMIC_ACQ_REL);
  if (sig != 0) {
    if (g_initialized && !g_disabled) {
      tl_holds_lock = 1;
      __atomic_signal_fence(__ATOMIC_SEQ_CST);
      pthread_mutex_lock(&g_lock);
      fua_rt_dump_locked(sig, /*allow_repeat=*/0);
      pthread_mutex_unlock(&g_lock);
      __atomic_signal_fence(__ATOMIC_SEQ_CST);
      tl_holds_lock = 0;
    }
    fua_restore_and_reraise(sig);
  }
}

static inline uint64_t fua_now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int detect_mpi_rank(void) {
  const char *vars[] = {"PALS_RANKID", "PMI_RANK", "SLURM_PROCID",
                        "OMPI_COMM_WORLD_RANK", "MV2_COMM_WORLD_RANK", NULL};
  for (int i = 0; vars[i] != NULL; ++i) {
    const char *v = getenv(vars[i]);
    if (v && v[0] != '\0') {
      char *end = NULL;
      long r = strtol(v, &end, 10);
      if (end != v && r >= 0 && r < INT_MAX)
        return (int)r;
    }
  }
  return 0;
}

static void prepare_output_path(void) {
  const char *env = getenv("FUA_RT_OUT");
  char rel_path[1024];
  if (!env || env[0] == '\0') {
    snprintf(rel_path, sizeof(rel_path), "fua_runtime_rank%d.json", g_mpi_rank);
  } else {
    size_t len = strlen(env);
    int ends_json = (len >= 5 && strcmp(env + len - 5, ".json") == 0);
    if (ends_json) {
      if (g_mpi_rank == 0) {
        snprintf(rel_path, sizeof(rel_path), "%s", env);
      } else {
        snprintf(rel_path, sizeof(rel_path), "%.*s_rank%d.json",
                 (int)(len - 5), env, g_mpi_rank);
      }
    } else {
      /* Directory path: ensure it exists at init time (never inside a signal). */
      struct stat st;
      if (stat(env, &st) != 0)
        (void)mkdir(env, 0755);
      if (env[len - 1] == '/')
        snprintf(rel_path, sizeof(rel_path), "%sfua_runtime_rank%d.json", env,
                 g_mpi_rank);
      else
        snprintf(rel_path, sizeof(rel_path), "%s/fua_runtime_rank%d.json", env,
                 g_mpi_rank);
    }
  }
  /* Resolve relative output paths against startup CWD so later chdir() calls
   * cannot misplace the profile written on exit or Ctrl+C. */
  if (rel_path[0] != '/') {
    char cwd[512];
    if (getcwd(cwd, sizeof(cwd)) != NULL) {
      size_t cwd_len = strlen(cwd);
      size_t rel_len = strlen(rel_path);
      if (cwd_len + 1 + rel_len < sizeof(g_out_path)) {
        memcpy(g_out_path, cwd, cwd_len);
        g_out_path[cwd_len] = '/';
        memcpy(g_out_path + cwd_len + 1, rel_path, rel_len + 1);
      } else {
        memcpy(g_out_path, rel_path, rel_len + 1);
      }
    } else {
      memcpy(g_out_path, rel_path, strlen(rel_path) + 1);
    }
  } else {
    memcpy(g_out_path, rel_path, strlen(rel_path) + 1);
  }
  size_t out_len = strlen(g_out_path);
  if (out_len + 5 < sizeof(g_out_tmp_path)) {
    memcpy(g_out_tmp_path, g_out_path, out_len);
    memcpy(g_out_tmp_path + out_len, ".tmp", 5);
  } else {
    g_out_tmp_path[0] = '\0';
  }
}

/* Set while this thread initializes. The preload library reports allocations
 * made by the initialization itself; waiting for g_init_once then deadlocks. */
static __thread int tl_in_init = 0;

static void fua_rt_init_body(void) {
  const char *dis = getenv("FUA_RT_DISABLE");
  if (dis && strcmp(dis, "1") == 0) {
    g_disabled = 1;
    g_initialized = 1;
    return;
  }
  const char *sm = getenv("FUA_RT_SAMPLE_MAPS");
  if (sm && strcmp(sm, "0") == 0)
    g_sample_maps = 0;

  const char *ar = getenv("FUA_RT_ALL_RANKS");
  if (ar && strcmp(ar, "1") == 0)
    g_all_ranks = 1;

  const char *ns = getenv("FUA_RT_NO_SIGNALS");
  if (ns && strcmp(ns, "1") == 0)
    g_install_signals = 0;

  g_mpi_rank = detect_mpi_rank();
  g_prog_start_ns = fua_now_ns();
  prepare_output_path();

  int32_t nloops = fua_rt_num_loops > 0 ? fua_rt_num_loops : 0;
  if (nloops > 0) {
    g_loops = (fua_loop_stat_t *)calloc((size_t)nloops, sizeof(fua_loop_stat_t));
    if (g_loops) {
      g_loops_cap = nloops;
      for (int32_t i = 0; i < nloops; ++i)
        g_loops[i].min_trip = INT64_MAX;
    }
  }

  int32_t nprocs = fua_rt_num_procs > 0 ? fua_rt_num_procs : 0;
  if (nprocs > 0) {
    g_procs = (fua_proc_stat_t *)calloc((size_t)nprocs, sizeof(fua_proc_stat_t));
    if (g_procs)
      g_procs_cap = nprocs;
  }

  fua_own_init();
  fua_trace_init(g_out_path);
  if (fua_own_on)
    g_sample_maps = 0; /* probes read arrays from the host */

  g_initialized = 1;
  if (g_install_signals)
    fua_install_signal_handlers();
}

static void fua_rt_init_impl(void) {
  tl_in_init = 1;
  fua_rt_init_body();
  tl_in_init = 0;
}

static inline void fua_ensure_init(void) {
  pthread_once(&g_init_once, fua_rt_init_impl);
  /* Re-check once after first Fortran hook in case Intel RTL / MPI_Init
   * replaced the constructor-time SIGINT/SIGTERM handler at startup. */
  if (g_install_signals && !g_disabled &&
      !__atomic_load_n(&g_signals_checked_post_init, __ATOMIC_RELAXED)) {
    if (__atomic_exchange_n(&g_signals_checked_post_init, 1,
                            __ATOMIC_ACQ_REL) == 0) {
      fua_install_signal_handlers();
    }
  }
}

static int64_t compute_trip_count(int64_t lb, int64_t ub, int64_t step) {
  if (step == 0)
    return 0;
  if (step > 0) {
    if (ub < lb)
      return 0;
    return (ub - lb) / step + 1;
  } else {
    if (lb < ub)
      return 0;
    int64_t neg_step = -step;
    if (neg_step <= 0)
      return 0;
    return (lb - ub) / neg_step + 1;
  }
}

static uint64_t hash_proc_stack(int32_t *out_procs, int32_t *out_depth) {
  int32_t d = tl_proc_depth;
  int32_t start = d > FUA_MAX_CTX_DEPTH ? (d - FUA_MAX_CTX_DEPTH) : 0;
  int32_t n = d - start;
  uint64_t h = 1469598103934665603ULL;
  for (int32_t i = 0; i < n; ++i) {
    int32_t pid = tl_proc_stack[start + i].proc_idx;
    out_procs[i] = pid;
    h ^= (uint64_t)(uint32_t)pid;
    h *= 1099511628211ULL;
  }
  *out_depth = n;
  return h;
}

/* Match `addr` against recorded live heap allocations (if LD_PRELOAD active). */
static void lookup_alloc_locked(uintptr_t addr, fua_arg_obs_t *obs) {
  if (!g_allocs || addr == 0)
    return;
  for (uint32_t i = 0; i < g_alloc_count; ++i) {
    const fua_alloc_rec_t *r = &g_allocs[i];
    if (!r->live)
      continue;
    if (addr >= r->base && (uint64_t)(addr - r->base) < r->bytes) {
      obs->alloc_id = r->alloc_id;
      obs->alloc_base = r->base;
      obs->alloc_bytes = r->bytes;
      obs->alloc_offset = (uint64_t)(addr - r->base);
      return;
    }
  }
}

void fua_rt_track_alloc(uintptr_t ptr, uint64_t bytes) {
  if (ptr == 0 || bytes < 1024 || tl_in_init)
    return;
  fua_ensure_init();
  if (g_disabled)
    return;
  fua_own_alloc(ptr, bytes);
  /* Allocate the tracking table outside g_lock so no critical section ever
   * invokes malloc/calloc while holding g_lock. */
  fua_alloc_rec_t *fresh = NULL;
  if (!__atomic_load_n(&g_allocs, __ATOMIC_ACQUIRE)) {
    fresh =
        (fua_alloc_rec_t *)calloc(FUA_ALLOC_TABLE_CAP, sizeof(fua_alloc_rec_t));
  }
  fua_lock();
  if (!g_allocs && fresh) {
    __atomic_store_n(&g_allocs, fresh, __ATOMIC_RELEASE);
    fresh = NULL;
  }
  if (g_allocs) {
    /* Reuse freed slot or append */
    uint32_t slot = g_alloc_count;
    for (uint32_t i = 0; i < g_alloc_count; ++i) {
      if (!g_allocs[i].live) {
        slot = i;
        break;
      }
    }
    if (slot < FUA_ALLOC_TABLE_CAP) {
      if (slot == g_alloc_count)
        g_alloc_count++;
      g_allocs[slot].base = ptr;
      g_allocs[slot].bytes = bytes;
      g_allocs[slot].alloc_id = g_next_alloc_id++;
      g_allocs[slot].live = 1;
    }
  }
  fua_unlock();
  if (fresh)
    free(fresh);
}

void fua_rt_track_free(uintptr_t ptr) {
  if (ptr == 0 || !g_initialized || g_disabled)
    return;
  fua_own_free(ptr);
  if (!g_allocs)
    return;
  fua_lock();
  for (uint32_t i = 0; i < g_alloc_count; ++i) {
    if (g_allocs[i].live && g_allocs[i].base == ptr) {
      g_allocs[i].live = 0;
      break;
    }
  }
  fua_unlock();
}

void fua_own_region(int32_t *proc, int32_t *loop) {
  *proc = tl_proc_depth > 0 ? tl_proc_stack[tl_proc_depth - 1].proc_idx : -1;
  /* Loops of callers do not belong to the current procedure. */
  int32_t from = tl_proc_depth > 0
                     ? tl_proc_stack[tl_proc_depth - 1].loop_depth_at_entry
                     : 0;
  *loop = tl_loop_depth > from ? tl_loop_stack[tl_loop_depth - 1].loop_idx : -1;
}

/* Charge a finished region to the innermost region still open. */
static void charge_parent(uint64_t elapsed) {
  int32_t proc_ld =
      tl_proc_depth > 0 ? tl_proc_stack[tl_proc_depth - 1].loop_depth_at_entry
                        : -1;
  if (tl_loop_depth > 0 && tl_loop_depth > proc_ld)
    tl_loop_stack[tl_loop_depth - 1].child_ns += elapsed;
  else if (tl_proc_depth > 0)
    tl_proc_stack[tl_proc_depth - 1].child_ns += elapsed;
}

/* Frames above the given depths were left without an exit hook (`if (x) return`,
 * EXIT, GOTO). What they were charged belongs to the region now closing. */
static uint64_t collect_leaked(int32_t loop_from, int32_t proc_from) {
  uint64_t ns = 0;
  for (int32_t i = loop_from; i < tl_loop_depth; ++i)
    ns += tl_loop_stack[i].child_ns;
  for (int32_t i = proc_from; i < tl_proc_depth; ++i)
    ns += tl_proc_stack[i].child_ns;
  return ns;
}

static void count_missed_exits(int32_t proc_from) {
  for (int32_t i = proc_from; i < tl_proc_depth; ++i)
    __atomic_fetch_add(&g_procs[tl_proc_stack[i].proc_idx].missed_exits, 1,
                       __ATOMIC_RELAXED);
}

void fua_rt_loop_enter(int32_t loop_idx, int64_t lb, int64_t ub, int64_t step) {
  fua_ensure_init();
  if (g_disabled || loop_idx < 0 || loop_idx >= g_loops_cap)
    return;

  if (fua_own_on)
    fua_own_loop_end(tl_loop_depth); /* a loop left without its exit hook */

  uint64_t t0 = fua_now_ns();
  int64_t trip = compute_trip_count(lb, ub, step);

  int32_t ctx_procs[FUA_MAX_CTX_DEPTH];
  int32_t ctx_depth = 0;
  uint64_t ctx_hash = hash_proc_stack(ctx_procs, &ctx_depth);

  int32_t ctx_slot = -1;
  fua_lock();
  fua_loop_stat_t *st = &g_loops[loop_idx];
  st->invocations++;
  if (trip > 0)
    st->total_iters += (uint64_t)trip;
  if (trip < st->min_trip)
    st->min_trip = trip;
  if (trip > st->max_trip)
    st->max_trip = trip;

  int found_b = 0;
  for (int32_t i = 0; i < st->num_bounds; ++i) {
    if (st->bounds[i].lb == lb && st->bounds[i].ub == ub &&
        st->bounds[i].step == step) {
      st->bounds[i].count++;
      found_b = 1;
      break;
    }
  }
  if (!found_b) {
    if (st->num_bounds < FUA_MAX_BOUNDS) {
      fua_bound_obs_t *b = &st->bounds[st->num_bounds++];
      b->lb = lb;
      b->ub = ub;
      b->step = step;
      b->trip = trip;
      b->count = 1;
    } else {
      st->bounds_overflow = 1;
    }
  }

  for (int32_t i = 0; i < st->num_ctxs; ++i) {
    if (st->ctxs[i].hash == ctx_hash && st->ctxs[i].depth == ctx_depth &&
        (ctx_depth == 0 ||
         memcmp(st->ctxs[i].procs, ctx_procs,
                (size_t)ctx_depth * sizeof(int32_t)) == 0)) {
      st->ctxs[i].invocations++;
      ctx_slot = i;
      break;
    }
  }
  if (ctx_slot < 0) {
    if (st->num_ctxs < FUA_MAX_CTXS) {
      ctx_slot = st->num_ctxs++;
      fua_ctx_obs_t *c = &st->ctxs[ctx_slot];
      c->hash = ctx_hash;
      c->depth = ctx_depth;
      for (int32_t j = 0; j < ctx_depth; ++j)
        c->procs[j] = ctx_procs[j];
      c->invocations = 1;
      c->wall_ns = 0;
    } else {
      st->ctxs_overflow = 1;
    }
  }
  fua_unlock();

  if (tl_loop_depth < FUA_LOOP_STACK_MAX) {
    tl_loop_stack[tl_loop_depth].loop_idx = loop_idx;
    tl_loop_stack[tl_loop_depth].start_ns = t0;
    tl_loop_stack[tl_loop_depth].child_ns = 0;
    tl_loop_stack[tl_loop_depth].ctx_slot = ctx_slot;
    tl_loop_depth++;
    if (fua_own_on)
      fua_own_loop_begin(loop_idx, tl_loop_depth - 1);
  }
}

void fua_rt_loop_exit(int32_t loop_idx) {
  if (!g_initialized || g_disabled || loop_idx < 0 || loop_idx >= g_loops_cap)
    return;
  uint64_t t1 = fua_now_ns();

  /* Find matching frame on thread-local shadow stack (self-heals early exits). */
  int32_t match = -1;
  for (int32_t i = tl_loop_depth - 1; i >= 0; --i) {
    if (tl_loop_stack[i].loop_idx == loop_idx) {
      match = i;
      break;
    }
  }
  if (match < 0)
    return;

  uint64_t elapsed =
      (t1 >= tl_loop_stack[match].start_ns)
          ? (t1 - tl_loop_stack[match].start_ns)
          : 0;
  int32_t ctx_slot = tl_loop_stack[match].ctx_slot;
  /* Procedures entered inside this loop have returned by now. */
  int32_t procs_left = tl_proc_depth;
  while (procs_left > 0 &&
         tl_proc_stack[procs_left - 1].loop_depth_at_entry > match)
    procs_left--;
  uint64_t child =
      tl_loop_stack[match].child_ns + collect_leaked(match + 1, procs_left);
  count_missed_exits(procs_left);
  tl_proc_depth = procs_left;
  if (fua_trace_on)
    fua_trace_end(loop_idx, match + 1);
  tl_loop_depth = match;
  if (fua_own_on)
    fua_own_loop_end(tl_loop_depth);
  charge_parent(elapsed);

  fua_lock();
  g_loops[loop_idx].wall_ns += elapsed;
  g_loops[loop_idx].self_ns += elapsed > child ? elapsed - child : 0;
  if (ctx_slot >= 0 && ctx_slot < g_loops[loop_idx].num_ctxs)
    g_loops[loop_idx].ctxs[ctx_slot].wall_ns += elapsed;
  fua_unlock();
}

void fua_rt_record_arg(int32_t loop_idx, int32_t slot, uintptr_t base_addr,
                       int64_t total_elems, int32_t elem_bytes, int32_t rank,
                       const int64_t *dims) {
  fua_ensure_init();
  if (g_disabled || loop_idx < 0 || loop_idx >= g_loops_cap || slot < 0 ||
      slot >= FUA_MAX_ARGS || base_addr == 0)
    return;
  if (fua_trace_on)
    fua_trace_arg(loop_idx, slot, tl_loop_depth, base_addr, total_elems,
                  elem_bytes);
  if (fua_own_on)
    fua_own_arg(loop_idx, slot, base_addr,
                (uint64_t)(total_elems > 0 ? total_elems : 0) *
                    (uint64_t)(elem_bytes > 0 ? elem_bytes : 0));

  int32_t clamped_rank = rank < 0 ? 0 : (rank > FUA_MAX_DIMS ? FUA_MAX_DIMS : rank);
  int64_t clean_dims[FUA_MAX_DIMS];
  for (int32_t d = 0; d < FUA_MAX_DIMS; ++d)
    clean_dims[d] = (d < clamped_rank && dims) ? dims[d] : 0;

  fua_lock();
  fua_arg_slot_t *as = &g_loops[loop_idx].args[slot];
  int found = 0;
  for (int32_t i = 0; i < as->num_obs; ++i) {
    fua_arg_obs_t *o = &as->obs[i];
    if (o->addr == base_addr && o->total_elems == total_elems &&
        o->elem_bytes == elem_bytes && o->rank == clamped_rank &&
        (clamped_rank == 0 ||
         memcmp(o->dims, clean_dims, (size_t)clamped_rank * sizeof(int64_t)) ==
             0)) {
      o->count++;
      found = 1;
      break;
    }
  }
  if (!found) {
    if (as->num_obs < FUA_MAX_ARG_OBS) {
      fua_arg_obs_t *o = &as->obs[as->num_obs++];
      memset(o, 0, sizeof(*o));
      o->addr = base_addr;
      o->total_elems = total_elems;
      o->elem_bytes = elem_bytes;
      o->rank = clamped_rank;
      for (int32_t d = 0; d < clamped_rank; ++d)
        o->dims[d] = clean_dims[d];
      o->count = 1;
      lookup_alloc_locked(base_addr, o);
    } else {
      as->obs_overflow = 1;
    }
  }
  fua_unlock();
}

void fua_rt_proc_enter(int32_t proc_idx) {
  fua_ensure_init();
  if (g_disabled || proc_idx < 0 || proc_idx >= g_procs_cap)
    return;

  uint64_t t0 = fua_now_ns();
  int32_t caller =
      (tl_proc_depth > 0) ? tl_proc_stack[tl_proc_depth - 1].proc_idx : -1;

  fua_lock();
  g_procs[proc_idx].invocations++;
  if (caller >= 0 && caller < g_procs_cap) {
    fua_proc_stat_t *cp = &g_procs[caller];
    int found = 0;
    for (int32_t i = 0; i < cp->num_edges; ++i) {
      if (cp->edges[i].callee_idx == proc_idx) {
        cp->edges[i].count++;
        found = 1;
        break;
      }
    }
    if (!found && cp->num_edges < FUA_MAX_EDGES_PER_PROC) {
      cp->edges[cp->num_edges].callee_idx = proc_idx;
      cp->edges[cp->num_edges].count = 1;
      cp->num_edges++;
    }
  }
  fua_unlock();

  if (tl_proc_depth < FUA_PROC_STACK_MAX) {
    tl_proc_stack[tl_proc_depth].proc_idx = proc_idx;
    tl_proc_stack[tl_proc_depth].start_ns = t0;
    tl_proc_stack[tl_proc_depth].child_ns = 0;
    tl_proc_stack[tl_proc_depth].loop_depth_at_entry = tl_loop_depth;
    tl_proc_depth++;
    if (fua_own_on)
      fua_own_loop_end(tl_loop_depth);
  }
}

void fua_rt_proc_exit(int32_t proc_idx) {
  if (!g_initialized || g_disabled || proc_idx < 0 || proc_idx >= g_procs_cap)
    return;
  uint64_t t1 = fua_now_ns();

  int32_t match = -1;
  for (int32_t i = tl_proc_depth - 1; i >= 0; --i) {
    if (tl_proc_stack[i].proc_idx == proc_idx) {
      match = i;
      break;
    }
  }
  if (match < 0)
    return;

  /* Unwind any loop frames left open by early RETURN / GOTO inside this proc. */
  int32_t entry_ld = tl_proc_stack[match].loop_depth_at_entry;
  uint64_t child =
      tl_proc_stack[match].child_ns + collect_leaked(entry_ld, match + 1);
  if (tl_loop_depth > entry_ld)
    tl_loop_depth = entry_ld;

  uint64_t elapsed =
      (t1 >= tl_proc_stack[match].start_ns)
          ? (t1 - tl_proc_stack[match].start_ns)
          : 0;
  count_missed_exits(match + 1);
  tl_proc_depth = match;
  if (fua_own_on)
    fua_own_loop_end(tl_loop_depth);
  charge_parent(elapsed);

  fua_lock();
  g_procs[proc_idx].wall_ns += elapsed;
  g_procs[proc_idx].self_ns += elapsed > child ? elapsed - child : 0;
  fua_unlock();
}

/* ---- CSR probe -----------------------------------------------------------
 * Called just after fua_rt_loop_enter on a row loop. The transpose position of
 * every entry is kept until the next probe so that value arrays can be tested
 * against it. Single-threaded use: loops are entered outside parallel regions. */
static struct {
  int32_t loop_idx;
  int64_t nnz;
  int64_t first; /* first entry number, native numbering */
  int64_t *transpose; /* -1: diagonal, external or unpaired */
} g_csr = {-1, 0, 0, NULL};

int32_t fua_rt_should_probe_csr(int32_t loop_idx) {
  if (!g_initialized || g_disabled || !g_sample_maps || loop_idx < 0 ||
      loop_idx >= g_loops_cap)
    return 0;
  uint64_t n = g_loops[loop_idx].invocations;
  if (n == 0 || n > (1u << (FUA_CSR_MAX_SAMPLES - 1)))
    return 0;
  return (n & (n - 1)) == 0;
}

/* row[0..nrow]: native entry numbers of the rows lb..ub, plus end.
 * col[0..]: columns, col[0] belongs to entry `col_base`. */
void fua_rt_probe_csr_c(int32_t loop_idx, int64_t lb, int64_t ub,
                        const int32_t *row, const int32_t *col,
                        int64_t col_base, int64_t ncol) {
  int64_t n = ub - lb + 1;
  g_csr.loop_idx = -1;
  if (n <= 0 || loop_idx < 0 || loop_idx >= g_loops_cap)
    return;
  int64_t first = row[0], last = row[n] - 1, nnz = last - first + 1;
  if (nnz <= 0 || first < col_base || last - col_base >= ncol)
    return;
  int64_t *tr = (int64_t *)realloc(g_csr.transpose, (size_t)nnz * sizeof *tr);
  if (!tr)
    return;
  g_csr.transpose = tr;
  const int32_t *c = col - col_base; /* index by native entry number */
  fua_csr_probe_t p;
  memset(&p, 0, sizeof p);
  p.rows = n;
  p.entries = nnz;
  p.min_row = INT64_MAX;
  for (int64_t i = 0; i < n; ++i) {
    int64_t b = row[i], e = row[i + 1];
    int64_t len = e - b;
    if (len < 0)
      return; /* not CSR after all */
    if (len < p.min_row)
      p.min_row = len;
    if (len > p.max_row)
      p.max_row = len;
    for (int64_t j = b; j < e; ++j) {
      int64_t k = c[j];
      tr[j - first] = -1;
      if (k == lb + i) {
        p.diagonal++;
        continue;
      }
      if (k < lb || k > ub) {
        p.external++;
        continue;
      }
      for (int64_t q = b; q < j; ++q)
        if (c[q] == k) {
          p.duplicates++;
          break;
        }
      int64_t found = -1;
      for (int64_t q = row[k - lb]; q < row[k - lb + 1]; ++q)
        if (c[q] == lb + i) {
          found = q;
          break;
        }
      if (found < 0)
        p.unpaired++;
      else
        tr[j - first] = found - first;
    }
  }
  fua_lock();
  fua_loop_stat_t *st = &g_loops[loop_idx];
  if (!st->csr)
    st->csr = (fua_csr_probe_t *)calloc(1, sizeof *st->csr);
  if (st->csr) {
    p.samples = st->csr->samples + 1;
    memcpy(p.values, st->csr->values, sizeof p.values);
    *st->csr = p;
    g_csr.loop_idx = loop_idx;
    g_csr.nnz = nnz;
    g_csr.first = first;
  }
  fua_unlock();
}

void fua_rt_probe_csr_value_c(int32_t loop_idx, int32_t k, const double *val,
                              int64_t val_base, int64_t nval) {
  if (g_csr.loop_idx != loop_idx || loop_idx < 0 || k < 0 ||
      k >= FUA_CSR_MAX_VALUES)
    return;
  if (g_csr.first < val_base || g_csr.first + g_csr.nnz > val_base + nval)
    return;
  const double *v = val + (g_csr.first - val_base);
  double sym = 0, anti = 0;
  for (int64_t j = 0; j < g_csr.nnz; ++j) {
    int64_t t = g_csr.transpose[j];
    if (t < 0)
      continue;
    double a = v[j], b = v[t];
    double m = fabs(a) > fabs(b) ? fabs(a) : fabs(b);
    if (m == 0)
      continue;
    double ds = fabs(a - b) / m, da = fabs(a + b) / m;
    if (ds > sym)
      sym = ds;
    if (da > anti)
      anti = da;
  }
  fua_lock();
  fua_csr_value_t *cv = &g_loops[loop_idx].csr->values[k];
  cv->samples++;
  if (sym > cv->max_sym_diff)
    cv->max_sym_diff = sym;
  if (anti > cv->max_anti_diff)
    cv->max_anti_diff = anti;
  fua_unlock();
}

int32_t fua_rt_should_probe_map(int32_t loop_idx, int32_t slot) {
  fua_ensure_init();
  if (g_disabled || !g_sample_maps || loop_idx < 0 || loop_idx >= g_loops_cap ||
      slot < 0 || slot >= FUA_MAX_ARGS)
    return 0;

  /* Fast unlocked read before taking mutex (monotonically 0 -> 1). */
  if (g_loops[loop_idx].args[slot].map_probe.probed)
    return 0;

  int32_t claimed = 0;
  fua_lock();
  if (!g_loops[loop_idx].args[slot].map_probe.probed) {
    g_loops[loop_idx].args[slot].map_probe.probed = 1;
    claimed = 1;
  }
  fua_unlock();
  return claimed;
}

void fua_rt_probe_map_begin(int32_t loop_idx, int32_t slot, int32_t rank,
                            int64_t total_elems) {
  if (tl_probe.bitset) {
    free(tl_probe.bitset);
    tl_probe.bitset = NULL;
  }
  memset(&tl_probe, 0, sizeof(tl_probe));
  tl_probe.active = 1;
  tl_probe.loop_idx = loop_idx;
  tl_probe.slot = slot;
  tl_probe.rank = rank;
  tl_probe.expected_elems = total_elems;
  tl_probe.min_val = INT64_MAX;
  tl_probe.max_val = INT64_MIN;

  if (rank == 1 && total_elems > 0 && total_elems <= FUA_PERM_BITSET_MAX) {
    size_t nbytes = (size_t)((total_elems + 8) / 8);
    tl_probe.bitset = (uint8_t *)calloc(nbytes, 1);
    if (tl_probe.bitset)
      tl_probe.bitset_cap = total_elems;
    else
      tl_probe.bitset_disabled = 1;
  } else {
    tl_probe.bitset_disabled = 1;
  }
}

void fua_rt_probe_map_chunk_i64(const int64_t *vals, int32_t nvals) {
  if (!tl_probe.active || !vals || nvals <= 0)
    return;
  for (int32_t i = 0; i < nvals; ++i) {
    int64_t v = vals[i];
    tl_probe.seen++;
    if (v < tl_probe.min_val)
      tl_probe.min_val = v;
    if (v > tl_probe.max_val)
      tl_probe.max_val = v;
    if (v < 0)
      tl_probe.has_negative = 1;
    if (v == 0)
      tl_probe.has_zero = 1;
    if (!tl_probe.bitset_disabled && !tl_probe.duplicate_found) {
      if (v >= 1 && v <= tl_probe.bitset_cap) {
        uint64_t idx = (uint64_t)(v - 1);
        uint8_t mask = (uint8_t)(1U << (idx & 7U));
        if (tl_probe.bitset[idx >> 3] & mask)
          tl_probe.duplicate_found = 1;
        else
          tl_probe.bitset[idx >> 3] |= mask;
      } else {
        /* Value outside 1..N -> cannot verify uniqueness with 1..N bitset */
        tl_probe.bitset_disabled = 1;
      }
    }
  }
}

void fua_rt_probe_map_end(int32_t loop_idx, int32_t slot) {
  if (!tl_probe.active)
    return;
  if (loop_idx >= 0 && loop_idx < g_loops_cap && slot >= 0 &&
      slot < FUA_MAX_ARGS && tl_probe.seen > 0) {
    int32_t all_unique =
        (!tl_probe.bitset_disabled && !tl_probe.duplicate_found) ? 1 : 0;
    int32_t is_perm =
        (all_unique && tl_probe.rank == 1 && tl_probe.min_val == 1 &&
         tl_probe.max_val == tl_probe.seen)
            ? 1
            : 0;
    fua_lock();
    fua_map_probe_t *mp = &g_loops[loop_idx].args[slot].map_probe;
    mp->valid = 1;
    mp->rank = tl_probe.rank;
    mp->count = tl_probe.seen;
    mp->min_val = tl_probe.min_val;
    mp->max_val = tl_probe.max_val;
    mp->has_negative = tl_probe.has_negative;
    mp->has_zero = tl_probe.has_zero;
    mp->all_unique = all_unique;
    mp->is_permutation = is_perm;
    fua_unlock();
  }
  if (tl_probe.bitset) {
    free(tl_probe.bitset);
    tl_probe.bitset = NULL;
  }
  tl_probe.active = 0;
}

/*===----------------------------------------------------------------------===*\
 * Async-signal-safe POSIX buffered writer (zero malloc, zero stdio).
 * Safe to invoke both on normal process exit and from SIGINT/SIGTERM/SIGUSR1.
\*===----------------------------------------------------------------------===*/

typedef struct {
  int fd;
  int err;
  size_t pos;
  size_t cap;
  char *buf;
} fua_wbuf_t;

static void wb_init(fua_wbuf_t *wb, int fd, char *buf, size_t cap) {
  wb->fd = fd;
  wb->err = 0;
  wb->pos = 0;
  wb->cap = cap;
  wb->buf = buf;
}

static void wb_flush(fua_wbuf_t *wb) {
  if (wb->err || wb->pos == 0)
    return;
  size_t off = 0;
  while (off < wb->pos) {
    ssize_t n = write(wb->fd, wb->buf + off, wb->pos - off);
    if (n > 0) {
      off += (size_t)n;
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      wb->err = errno ? errno : EIO;
      break;
    }
  }
  wb->pos = 0;
}

static void wb_write(fua_wbuf_t *wb, const char *s, size_t len) {
  if (wb->err || !s || len == 0)
    return;
  while (len > 0) {
    size_t avail = wb->cap - wb->pos;
    if (avail == 0) {
      wb_flush(wb);
      if (wb->err)
        return;
      avail = wb->cap;
    }
    size_t chunk = len < avail ? len : avail;
    memcpy(wb->buf + wb->pos, s, chunk);
    wb->pos += chunk;
    s += chunk;
    len -= chunk;
  }
}

static void wb_putc(fua_wbuf_t *wb, char c) {
  if (wb->err)
    return;
  if (wb->pos == wb->cap) {
    wb_flush(wb);
    if (wb->err)
      return;
  }
  wb->buf[wb->pos++] = c;
}

static void wb_puts(fua_wbuf_t *wb, const char *s) {
  if (!s)
    return;
  wb_write(wb, s, strlen(s));
}

static void wb_put_u64(fua_wbuf_t *wb, uint64_t v) {
  char tmp[24];
  size_t n = 0;
  do {
    tmp[n++] = (char)('0' + (v % 10ULL));
    v /= 10ULL;
  } while (v != 0ULL);
  while (n > 0)
    wb_putc(wb, tmp[--n]);
}

static void wb_put_i64(fua_wbuf_t *wb, int64_t v) {
  if (v < 0) {
    wb_putc(wb, '-');
    /* Avoid signed overflow UB on INT64_MIN. */
    uint64_t uv = (uint64_t)(-(v + 1)) + 1ULL;
    wb_put_u64(wb, uv);
  } else {
    wb_put_u64(wb, (uint64_t)v);
  }
}

static void wb_put_hex(fua_wbuf_t *wb, uint64_t v) {
  static const char hex[] = "0123456789abcdef";
  char tmp[16];
  size_t n = 0;
  do {
    tmp[n++] = hex[v & 0xFULL];
    v >>= 4;
  } while (v != 0ULL);
  while (n > 0)
    wb_putc(wb, tmp[--n]);
}

static void wb_put_json_str(fua_wbuf_t *wb, const char *s) {
  static const char hex[] = "0123456789abcdef";
  wb_putc(wb, '"');
  if (s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
      switch (*p) {
      case '"':
        wb_write(wb, "\\\"", 2);
        break;
      case '\\':
        wb_write(wb, "\\\\", 2);
        break;
      case '\n':
        wb_write(wb, "\\n", 2);
        break;
      case '\r':
        wb_write(wb, "\\r", 2);
        break;
      case '\t':
        wb_write(wb, "\\t", 2);
        break;
      default:
        if (*p < 0x20U) {
          char esc[6];
          esc[0] = '\\';
          esc[1] = 'u';
          esc[2] = '0';
          esc[3] = '0';
          esc[4] = hex[(*p >> 4) & 0xFU];
          esc[5] = hex[*p & 0xFU];
          wb_write(wb, esc, 6);
        } else {
          wb_putc(wb, (char)*p);
        }
      }
    }
  }
  wb_putc(wb, '"');
}

static void wb_put_ms_2dp(fua_wbuf_t *wb, uint64_t ns) {
  uint64_t centi_ms = (ns + 5000ULL) / 10000ULL;
  uint64_t whole = centi_ms / 100ULL;
  uint64_t frac = centi_ms % 100ULL;
  wb_put_u64(wb, whole);
  wb_putc(wb, '.');
  wb_putc(wb, (char)('0' + (frac / 10ULL)));
  wb_putc(wb, (char)('0' + (frac % 10ULL)));
}

static int32_t clamp_i32(int32_t v, int32_t hi) {
  if (v < 0)
    return 0;
  return v > hi ? hi : v;
}

/* Async-signal-safe JSON dumper. Caller holds g_lock (except best-effort
 * fallback after timeout in signal context). */
static void fua_rt_dump_locked(int interrupted_sig, int allow_repeat) {
  if (!allow_repeat && g_dumped)
    return;
  if (!allow_repeat)
    g_dumped = 1;

  if (g_mpi_rank != 0 && !g_all_ranks)
    return;

  uint64_t prog_end_ns = fua_now_ns();
  uint64_t total_prog_ns =
      (prog_end_ns >= g_prog_start_ns) ? (prog_end_ns - g_prog_start_ns) : 0;

  const char *write_path =
      (g_out_tmp_path[0] != '\0') ? g_out_tmp_path : g_out_path;
  int fd = open(write_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    char ebuf[512];
    fua_wbuf_t ew;
    wb_init(&ew, STDERR_FILENO, ebuf, sizeof(ebuf));
    wb_puts(&ew, "[fua-rt] error: cannot open '");
    wb_puts(&ew, write_path);
    wb_puts(&ew, "' for writing (errno=");
    wb_put_i64(&ew, (int64_t)errno);
    wb_puts(&ew, ")\n");
    wb_flush(&ew);
    return;
  }

  int32_t exercised_loops = 0;
  uint64_t tracked_loop_ns = 0;
  for (int32_t i = 0; i < g_loops_cap; ++i) {
    if (g_loops[i].invocations > 0) {
      exercised_loops++;
      tracked_loop_ns += g_loops[i].self_ns;
    }
  }
  int32_t exercised_procs = 0;
  for (int32_t i = 0; i < g_procs_cap; ++i) {
    if (g_procs[i].invocations > 0)
      exercised_procs++;
  }

  char io_buf[16384];
  fua_wbuf_t wb;
  wb_init(&wb, fd, io_buf, sizeof(io_buf));

  wb_puts(&wb, "{\n");
  wb_puts(&wb, "  \"schema_version\": 1,\n");
  wb_puts(&wb, "  \"project_name\": ");
  wb_put_json_str(&wb, fua_rt_project_name);
  wb_puts(&wb, ",\n");
  wb_puts(&wb, "  \"mpi_rank\": ");
  wb_put_i64(&wb, (int64_t)g_mpi_rank);
  wb_puts(&wb, ",\n");
  wb_puts(&wb, "  \"pid\": ");
  wb_put_i64(&wb, (int64_t)getpid());
  wb_puts(&wb, ",\n");
  wb_puts(&wb, "  \"interrupted_by_signal\": ");
  wb_put_i64(&wb, (int64_t)interrupted_sig);
  wb_puts(&wb, ",\n");
  wb_puts(&wb, "  \"total_program_wall_ns\": ");
  wb_put_u64(&wb, total_prog_ns);
  wb_puts(&wb, ",\n");
  wb_puts(&wb, "  \"total_tracked_loop_wall_ns\": ");
  wb_put_u64(&wb, tracked_loop_ns);
  wb_puts(&wb, ",\n");
  wb_puts(&wb, "  \"instrumented_loops\": ");
  wb_put_i64(&wb, (int64_t)g_loops_cap);
  wb_puts(&wb, ",\n");
  wb_puts(&wb, "  \"exercised_loops\": ");
  wb_put_i64(&wb, (int64_t)exercised_loops);
  wb_puts(&wb, ",\n");
  wb_puts(&wb, "  \"instrumented_procs\": ");
  wb_put_i64(&wb, (int64_t)g_procs_cap);
  wb_puts(&wb, ",\n");
  wb_puts(&wb, "  \"exercised_procs\": ");
  wb_put_i64(&wb, (int64_t)exercised_procs);
  wb_puts(&wb, ",\n");

  /* Procedures */
  wb_puts(&wb, "  \"procedures\": [\n");
  int first_proc = 1;
  for (int32_t i = 0; i < g_procs_cap; ++i) {
    const fua_proc_stat_t *ps = &g_procs[i];
    const fua_rt_proc_meta_t *pm = &fua_rt_proc_table[i];
    if (!first_proc)
      wb_puts(&wb, ",\n");
    first_proc = 0;
    wb_puts(&wb, "    {\"proc_idx\": ");
    wb_put_i64(&wb, (int64_t)i);
    wb_puts(&wb, ", \"sym_name\": ");
    wb_put_json_str(&wb, pm->sym_name);
    wb_puts(&wb, ", \"display_name\": ");
    wb_put_json_str(&wb, pm->display_name);
    wb_puts(&wb, ", \"rel_path\": ");
    wb_put_json_str(&wb, pm->rel_path);
    wb_puts(&wb, ", \"source_line\": ");
    wb_put_i64(&wb, (int64_t)pm->source_line);
    wb_puts(&wb, ", \"invocations\": ");
    wb_put_u64(&wb, ps->invocations);
    wb_puts(&wb, ", \"wall_ns\": ");
    wb_put_u64(&wb, ps->wall_ns);
    wb_puts(&wb, ", \"self_ns\": ");
    wb_put_u64(&wb, ps->self_ns);
    wb_puts(&wb, ", \"missed_exits\": ");
    wb_put_u64(&wb, ps->missed_exits);
    wb_puts(&wb, ", \"callees\": [");
    int32_t nedges = clamp_i32(ps->num_edges, FUA_MAX_EDGES_PER_PROC);
    for (int32_t e = 0; e < nedges; ++e) {
      if (e > 0)
        wb_puts(&wb, ", ");
      wb_puts(&wb, "{\"callee_idx\": ");
      wb_put_i64(&wb, (int64_t)ps->edges[e].callee_idx);
      wb_puts(&wb, ", \"count\": ");
      wb_put_u64(&wb, ps->edges[e].count);
      wb_putc(&wb, '}');
    }
    wb_puts(&wb, "]}");
  }
  wb_puts(&wb, "\n  ],\n");

  /* Loops */
  wb_puts(&wb, "  \"loops\": [\n");
  int first_loop = 1;
  for (int32_t i = 0; i < g_loops_cap; ++i) {
    const fua_loop_stat_t *ls = &g_loops[i];
    const fua_rt_loop_meta_t *lm = &fua_rt_loop_table[i];
    if (!first_loop)
      wb_puts(&wb, ",\n");
    first_loop = 0;
    wb_puts(&wb, "    {\n");
    wb_puts(&wb, "      \"loop_idx\": ");
    wb_put_i64(&wb, (int64_t)i);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"loop_id\": ");
    wb_put_json_str(&wb, lm->loop_id);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"enclosing_func\": ");
    wb_put_json_str(&wb, lm->enclosing_func);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"rel_path\": ");
    wb_put_json_str(&wb, lm->rel_path);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"source_line\": ");
    wb_put_i64(&wb, (int64_t)lm->source_line);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"exercised\": ");
    wb_puts(&wb, ls->invocations > 0 ? "true" : "false");
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"invocations\": ");
    wb_put_u64(&wb, ls->invocations);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"total_iters\": ");
    wb_put_u64(&wb, ls->total_iters);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"min_trip\": ");
    wb_put_i64(&wb, ls->invocations > 0 ? ls->min_trip : 0);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"max_trip\": ");
    wb_put_i64(&wb, ls->max_trip);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"wall_ns\": ");
    wb_put_u64(&wb, ls->wall_ns);
    wb_puts(&wb, ",\n");
    wb_puts(&wb, "      \"self_ns\": ");
    wb_put_u64(&wb, ls->self_ns);
    wb_puts(&wb, ",\n");

    if (ls->csr) {
      const fua_csr_probe_t *cp = ls->csr;
      wb_puts(&wb, "      \"csr_probe\": {\"samples\": ");
      wb_put_i64(&wb, cp->samples);
      wb_puts(&wb, ", \"rows\": ");
      wb_put_i64(&wb, cp->rows);
      wb_puts(&wb, ", \"entries\": ");
      wb_put_i64(&wb, cp->entries);
      wb_puts(&wb, ", \"min_row\": ");
      wb_put_i64(&wb, cp->min_row);
      wb_puts(&wb, ", \"max_row\": ");
      wb_put_i64(&wb, cp->max_row);
      wb_puts(&wb, ", \"diagonal\": ");
      wb_put_i64(&wb, cp->diagonal);
      wb_puts(&wb, ", \"external\": ");
      wb_put_i64(&wb, cp->external);
      wb_puts(&wb, ", \"duplicates\": ");
      wb_put_i64(&wb, cp->duplicates);
      wb_puts(&wb, ", \"unpaired\": ");
      wb_put_i64(&wb, cp->unpaired);
      wb_puts(&wb, ", \"values\": [");
      for (int32_t k = 0, nv = 0; k < FUA_CSR_MAX_VALUES; ++k) {
        const fua_csr_value_t *cv = &cp->values[k];
        if (!cv->samples)
          continue;
        if (nv++)
          wb_puts(&wb, ", ");
        /* Integers, since the dump may run in a signal handler: units of
         * 1e-15, saturated. */
        wb_puts(&wb, "{\"index\": ");
        wb_put_i64(&wb, k);
        wb_puts(&wb, ", \"samples\": ");
        wb_put_i64(&wb, cv->samples);
        wb_puts(&wb, ", \"sym_diff_e15\": ");
        wb_put_i64(&wb, cv->max_sym_diff < 1e3
                            ? (int64_t)(cv->max_sym_diff * 1e15 + 0.999)
                            : INT64_MAX);
        wb_puts(&wb, ", \"anti_diff_e15\": ");
        wb_put_i64(&wb, cv->max_anti_diff < 1e3
                            ? (int64_t)(cv->max_anti_diff * 1e15 + 0.999)
                            : INT64_MAX);
        wb_putc(&wb, '}');
      }
      wb_puts(&wb, "]},\n");
    }

    /* Bounds */
    wb_puts(&wb, "      \"bounds\": [");
    int32_t nbounds = clamp_i32(ls->num_bounds, FUA_MAX_BOUNDS);
    for (int32_t b = 0; b < nbounds; ++b) {
      if (b > 0)
        wb_puts(&wb, ", ");
      wb_puts(&wb, "{\"lb\": ");
      wb_put_i64(&wb, ls->bounds[b].lb);
      wb_puts(&wb, ", \"ub\": ");
      wb_put_i64(&wb, ls->bounds[b].ub);
      wb_puts(&wb, ", \"step\": ");
      wb_put_i64(&wb, ls->bounds[b].step);
      wb_puts(&wb, ", \"trip\": ");
      wb_put_i64(&wb, ls->bounds[b].trip);
      wb_puts(&wb, ", \"count\": ");
      wb_put_u64(&wb, ls->bounds[b].count);
      wb_putc(&wb, '}');
    }
    wb_puts(&wb, "],\n");

    /* Call contexts */
    wb_puts(&wb, "      \"call_contexts\": [");
    int32_t nctxs = clamp_i32(ls->num_ctxs, FUA_MAX_CTXS);
    for (int32_t c = 0; c < nctxs; ++c) {
      if (c > 0)
        wb_puts(&wb, ", ");
      wb_puts(&wb, "{\"invocations\": ");
      wb_put_u64(&wb, ls->ctxs[c].invocations);
      wb_puts(&wb, ", \"wall_ns\": ");
      wb_put_u64(&wb, ls->ctxs[c].wall_ns);
      wb_puts(&wb, ", \"stack\": [");
      int32_t depth = clamp_i32(ls->ctxs[c].depth, FUA_MAX_CTX_DEPTH);
      for (int32_t k = 0; k < depth; ++k) {
        if (k > 0)
          wb_puts(&wb, ", ");
        int32_t pid = ls->ctxs[c].procs[k];
        if (pid >= 0 && pid < g_procs_cap) {
          wb_put_json_str(&wb, fua_rt_proc_table[pid].display_name);
        } else {
          wb_puts(&wb, "\"proc_");
          wb_put_i64(&wb, (int64_t)pid);
          wb_putc(&wb, '"');
        }
      }
      wb_puts(&wb, "]}");
    }
    wb_puts(&wb, "],\n");

    /* Arguments */
    wb_puts(&wb, "      \"args\": [");
    int first_arg = 1;
    int32_t nargs = clamp_i32(lm->num_args, FUA_MAX_ARGS);
    for (int32_t a = 0; a < nargs; ++a) {
      const fua_arg_slot_t *as = &ls->args[a];
      int32_t nobs = clamp_i32(as->num_obs, FUA_MAX_ARG_OBS);
      if (nobs == 0 && !as->map_probe.valid)
        continue;
      if (!first_arg)
        wb_puts(&wb, ", ");
      first_arg = 0;
      const fua_rt_arg_meta_t *am = &lm->args[a];
      wb_puts(&wb, "{\"slot\": ");
      wb_put_i64(&wb, (int64_t)a);
      wb_puts(&wb, ", \"local_expr\": ");
      wb_put_json_str(&wb, am->local_expr);
      wb_puts(&wb, ", \"target_name\": ");
      wb_put_json_str(&wb, am->target_name);
      wb_puts(&wb, ", \"target_key\": ");
      wb_put_json_str(&wb, am->target_key);
      wb_puts(&wb, ", \"is_map\": ");
      wb_puts(&wb, am->is_map ? "true" : "false");
      wb_puts(&wb, ", \"observations\": [");
      for (int32_t o = 0; o < nobs; ++o) {
        const fua_arg_obs_t *ob = &as->obs[o];
        if (o > 0)
          wb_puts(&wb, ", ");
        wb_puts(&wb, "{\"addr\": \"0x");
        wb_put_hex(&wb, (uint64_t)ob->addr);
        wb_puts(&wb, "\", \"addr_u64\": ");
        wb_put_u64(&wb, (uint64_t)ob->addr);
        wb_puts(&wb, ", \"total_elems\": ");
        wb_put_i64(&wb, ob->total_elems);
        wb_puts(&wb, ", \"elem_bytes\": ");
        wb_put_i64(&wb, (int64_t)ob->elem_bytes);
        wb_puts(&wb, ", \"rank\": ");
        int32_t rk = clamp_i32(ob->rank, FUA_MAX_DIMS);
        wb_put_i64(&wb, (int64_t)rk);
        wb_puts(&wb, ", \"dims\": [");
        for (int32_t d = 0; d < rk; ++d) {
          if (d > 0)
            wb_puts(&wb, ", ");
          wb_put_i64(&wb, ob->dims[d]);
        }
        wb_puts(&wb, "], \"count\": ");
        wb_put_u64(&wb, ob->count);
        if (ob->alloc_id != 0) {
          wb_puts(&wb, ", \"alloc_id\": ");
          wb_put_u64(&wb, ob->alloc_id);
          wb_puts(&wb, ", \"alloc_base_u64\": ");
          wb_put_u64(&wb, (uint64_t)ob->alloc_base);
          wb_puts(&wb, ", \"alloc_bytes\": ");
          wb_put_u64(&wb, ob->alloc_bytes);
          wb_puts(&wb, ", \"alloc_offset\": ");
          wb_put_u64(&wb, ob->alloc_offset);
        }
        wb_putc(&wb, '}');
      }
      wb_putc(&wb, ']');
      if (as->map_probe.valid) {
        const fua_map_probe_t *mp = &as->map_probe;
        wb_puts(&wb, ", \"map_probe\": {\"rank\": ");
        wb_put_i64(&wb, (int64_t)mp->rank);
        wb_puts(&wb, ", \"count\": ");
        wb_put_i64(&wb, mp->count);
        wb_puts(&wb, ", \"min_val\": ");
        wb_put_i64(&wb, mp->min_val);
        wb_puts(&wb, ", \"max_val\": ");
        wb_put_i64(&wb, mp->max_val);
        wb_puts(&wb, ", \"has_negative\": ");
        wb_puts(&wb, mp->has_negative ? "true" : "false");
        wb_puts(&wb, ", \"has_zero\": ");
        wb_puts(&wb, mp->has_zero ? "true" : "false");
        wb_puts(&wb, ", \"all_unique\": ");
        wb_puts(&wb, mp->all_unique ? "true" : "false");
        wb_puts(&wb, ", \"is_permutation\": ");
        wb_puts(&wb, mp->is_permutation ? "true" : "false");
        wb_putc(&wb, '}');
      }
      wb_putc(&wb, '}');
    }
    wb_puts(&wb, "]\n");
    wb_puts(&wb, "    }");
  }
  wb_puts(&wb, "\n  ]\n");
  wb_puts(&wb, "}\n");
  wb_flush(&wb);

  int write_err = wb.err;
  if (close(fd) != 0 && write_err == 0)
    write_err = errno ? errno : EIO;

  if (write_err != 0) {
    if (write_path == g_out_tmp_path)
      (void)unlink(g_out_tmp_path);
    char ebuf[512];
    fua_wbuf_t ew;
    wb_init(&ew, STDERR_FILENO, ebuf, sizeof(ebuf));
    wb_puts(&ew, "[fua-rt] error: failed writing '");
    wb_puts(&ew, g_out_path);
    wb_puts(&ew, "' (errno=");
    wb_put_i64(&ew, (int64_t)write_err);
    wb_puts(&ew, ")\n");
    wb_flush(&ew);
    return;
  }

  if (write_path == g_out_tmp_path) {
    if (rename(g_out_tmp_path, g_out_path) != 0) {
      int rerr = errno;
      (void)unlink(g_out_tmp_path);
      char ebuf[512];
      fua_wbuf_t ew;
      wb_init(&ew, STDERR_FILENO, ebuf, sizeof(ebuf));
      wb_puts(&ew, "[fua-rt] error: failed renaming temp profile to '");
      wb_puts(&ew, g_out_path);
      wb_puts(&ew, "' (errno=");
      wb_put_i64(&ew, (int64_t)rerr);
      wb_puts(&ew, ")\n");
      wb_flush(&ew);
      return;
    }
  }

  char mbuf[512];
  fua_wbuf_t mw;
  wb_init(&mw, STDERR_FILENO, mbuf, sizeof(mbuf));
  if (interrupted_sig > 0) {
    wb_puts(&mw, "[fua-rt] Caught signal ");
    wb_put_i64(&mw, (int64_t)interrupted_sig);
    wb_puts(&mw, "; wrote runtime profile -> ");
  } else if (allow_repeat) {
    wb_puts(&mw, "[fua-rt] Caught SIGUSR1; wrote live snapshot -> ");
  } else {
    wb_puts(&mw, "[fua-rt] Wrote runtime profile -> ");
  }
  wb_puts(&mw, g_out_path);
  wb_puts(&mw, " (");
  wb_put_i64(&mw, (int64_t)exercised_loops);
  wb_putc(&mw, '/');
  wb_put_i64(&mw, (int64_t)g_loops_cap);
  wb_puts(&mw, " loops exercised, ");
  wb_put_ms_2dp(&mw, tracked_loop_ns);
  wb_puts(&mw, " ms tracked loop time)\n");
  wb_flush(&mw);
}

void fua_rt_dump_now(void) {
  if (!g_initialized || g_disabled)
    return;
  fua_lock();
  fua_rt_dump_locked(0, /*allow_repeat=*/0);
  fua_unlock();
}

static void fua_rt_signal_handler(int sig);

static void fua_restore_and_reraise(int sig) {
  const struct sigaction *prev = NULL;
  if (sig == SIGINT && g_have_prev_sigint)
    prev = &g_prev_sigint;
  else if (sig == SIGTERM && g_have_prev_sigterm)
    prev = &g_prev_sigterm;

  int is_prev_valid = 0;
  if (prev) {
    if (prev->sa_flags & SA_SIGINFO)
      is_prev_valid = 1;
    else if (prev->sa_handler != SIG_IGN &&
             prev->sa_handler != fua_rt_signal_handler)
      is_prev_valid = 1;
  }
  if (is_prev_valid) {
    (void)sigaction(sig, prev, NULL);
  } else {
    struct sigaction dfl;
    memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    (void)sigaction(sig, &dfl, NULL);
  }

  sigset_t unblock;
  sigemptyset(&unblock);
  sigaddset(&unblock, sig);
  (void)sigprocmask(SIG_UNBLOCK, &unblock, NULL);

  (void)raise(sig);
}

static void fua_rt_signal_handler(int sig) {
  int saved_errno = errno;

  if (!g_initialized || g_disabled) {
    if (sig != SIGUSR1)
      fua_restore_and_reraise(sig);
    errno = saved_errno;
    return;
  }

  /* Live non-terminating snapshot (kill -USR1 / scancel --signal=USR1). */
  if (sig == SIGUSR1) {
    if (tl_holds_lock || pthread_mutex_trylock(&g_lock) != 0) {
      __atomic_store_n(&g_pending_usr1, 1, __ATOMIC_RELEASE);
    } else {
      tl_holds_lock = 1;
      __atomic_signal_fence(__ATOMIC_SEQ_CST);
      fua_rt_dump_locked(0, /*allow_repeat=*/1);
      pthread_mutex_unlock(&g_lock);
      __atomic_signal_fence(__ATOMIC_SEQ_CST);
      tl_holds_lock = 0;
    }
    errno = saved_errno;
    return;
  }

  /* Terminal signals: SIGINT (Ctrl+C) and SIGTERM (Slurm timeout/cancel). */
  if (__atomic_exchange_n(&g_in_signal_handler, 1, __ATOMIC_SEQ_CST) != 0) {
    /* Second Ctrl+C while dumping -> terminate immediately with SIG_DFL. */
    struct sigaction dfl;
    memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    (void)sigaction(sig, &dfl, NULL);
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, sig);
    (void)sigprocmask(SIG_UNBLOCK, &unblock, NULL);
    (void)raise(sig);
    _exit(128 + sig);
  }

  /* If this exact thread holds g_lock (critical section is ~50 ns), defer the
   * dump + reraise to fua_unlock() so we never self-deadlock. */
  if (tl_holds_lock) {
    __atomic_store_n(&g_pending_sig, sig, __ATOMIC_RELEASE);
    __atomic_store_n(&g_in_signal_handler, 0, __ATOMIC_RELEASE);
    errno = saved_errno;
    return;
  }

  /* Wait briefly if another thread holds g_lock, then dump safely. */
  int locked = 0;
  for (int attempt = 0; attempt < 5000; ++attempt) {
    if (pthread_mutex_trylock(&g_lock) == 0) {
      locked = 1;
      break;
    }
    sched_yield();
  }
  if (locked) {
    tl_holds_lock = 1;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    fua_rt_dump_locked(sig, /*allow_repeat=*/0);
    pthread_mutex_unlock(&g_lock);
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    tl_holds_lock = 0;
  } else {
    /* Best-effort clamped dump if another thread froze while holding g_lock. */
    fua_rt_dump_locked(sig, /*allow_repeat=*/0);
  }

  __atomic_store_n(&g_in_signal_handler, 0, __ATOMIC_RELEASE);
  fua_restore_and_reraise(sig);
  errno = saved_errno;
}

static void fua_install_one_signal(int sig, struct sigaction *prev_out,
                                   int *have_prev, int only_if_dfl, int flags) {
  struct sigaction cur;
  if (sigaction(sig, NULL, &cur) != 0)
    return;
  if (!(cur.sa_flags & SA_SIGINFO)) {
    if (cur.sa_handler == fua_rt_signal_handler)
      return;
    if (cur.sa_handler == SIG_IGN)
      return;
    if (only_if_dfl && cur.sa_handler != SIG_DFL)
      return;
  } else if (only_if_dfl) {
    return;
  }

  if (prev_out && have_prev) {
    *prev_out = cur;
    *have_prev = 1;
  }

  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = fua_rt_signal_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = flags;
  (void)sigaction(sig, &sa, NULL);
}

static void fua_install_signal_handlers(void) {
  fua_install_one_signal(SIGINT, &g_prev_sigint, &g_have_prev_sigint,
                         /*only_if_dfl=*/0, 0);
  fua_install_one_signal(SIGTERM, &g_prev_sigterm, &g_have_prev_sigterm,
                         /*only_if_dfl=*/0, 0);
  fua_install_one_signal(SIGUSR1, NULL, NULL, /*only_if_dfl=*/1, SA_RESTART);
}

__attribute__((constructor)) static void fua_rt_ctor(void) {
  pthread_once(&g_init_once, fua_rt_init_impl);
}

__attribute__((destructor)) static void fua_rt_fini(void) {
  fua_own_dump(g_out_path);
  fua_trace_close();
  fua_rt_dump_now();
}
