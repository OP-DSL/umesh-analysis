/*===-- fua_rt.c - Portable in-memory runtime aggregator for FUA ----------===*\
 *
 * Aggregates loop execution counts, wall times, (lb, ub, step) bounds,
 * call-stack contexts, observed array base addresses & shapes, optional
 * one-shot map value probes, and optional LD_PRELOAD heap regions in memory.
 *
 * Performs ZERO I/O during execution; dumps a single compact JSON file on
 * process exit (rank 0 only under MPI unless FUA_RT_ALL_RANKS=1).
 *
 * Environment variables:
 *   FUA_RT_OUT=<path>        Output file (.json) or directory (default: ".")
 *   FUA_RT_ALL_RANKS=1       Write per-rank JSON files instead of rank 0 only
 *   FUA_RT_SAMPLE_MAPS=0     Disable one-shot integer map value probing
 *   FUA_RT_DISABLE=1         Disable all recording at runtime (kill-switch)
 *
\*===----------------------------------------------------------------------===*/

#define _POSIX_C_SOURCE 200809L

#include "fua_rt.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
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

typedef struct {
  uint64_t invocations;
  uint64_t total_iters;
  int64_t min_trip;
  int64_t max_trip;
  uint64_t wall_ns;
  int32_t num_bounds;
  int32_t bounds_overflow;
  fua_bound_obs_t bounds[FUA_MAX_BOUNDS];
  int32_t num_ctxs;
  int32_t ctxs_overflow;
  fua_ctx_obs_t ctxs[FUA_MAX_CTXS];
  fua_arg_slot_t args[FUA_MAX_ARGS];
} fua_loop_stat_t;

typedef struct {
  int32_t callee_idx;
  uint64_t count;
} fua_edge_stat_t;

typedef struct {
  uint64_t invocations;
  uint64_t wall_ns;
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
  int32_t ctx_slot;
} fua_loop_frame_t;

typedef struct {
  int32_t proc_idx;
  uint64_t start_ns;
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
static int g_initialized = 0;
static int g_disabled = 0;
static int g_sample_maps = 1;
static int g_dumped = 0;
static int g_mpi_rank = 0;
static uint64_t g_prog_start_ns = 0;

static fua_loop_stat_t *g_loops = NULL;
static int32_t g_loops_cap = 0;
static fua_proc_stat_t *g_procs = NULL;
static int32_t g_procs_cap = 0;

static fua_alloc_rec_t *g_allocs = NULL;
static uint32_t g_alloc_count = 0;
static uint64_t g_next_alloc_id = 1;

/* Thread-local shadow stacks & probe accumulator */
static __thread fua_loop_frame_t tl_loop_stack[FUA_LOOP_STACK_MAX];
static __thread int32_t tl_loop_depth = 0;
static __thread fua_proc_frame_t tl_proc_stack[FUA_PROC_STACK_MAX];
static __thread int32_t tl_proc_depth = 0;
static __thread fua_probe_accum_t tl_probe;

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

static void fua_rt_init_impl(void) {
  const char *dis = getenv("FUA_RT_DISABLE");
  if (dis && strcmp(dis, "1") == 0) {
    g_disabled = 1;
    g_initialized = 1;
    return;
  }
  const char *sm = getenv("FUA_RT_SAMPLE_MAPS");
  if (sm && strcmp(sm, "0") == 0)
    g_sample_maps = 0;

  g_mpi_rank = detect_mpi_rank();
  g_prog_start_ns = fua_now_ns();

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

  g_initialized = 1;
}

static inline void fua_ensure_init(void) {
  pthread_once(&g_init_once, fua_rt_init_impl);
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
  if (ptr == 0 || bytes < 1024)
    return;
  fua_ensure_init();
  if (g_disabled)
    return;
  pthread_mutex_lock(&g_lock);
  if (!g_allocs) {
    g_allocs =
        (fua_alloc_rec_t *)calloc(FUA_ALLOC_TABLE_CAP, sizeof(fua_alloc_rec_t));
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
  pthread_mutex_unlock(&g_lock);
}

void fua_rt_track_free(uintptr_t ptr) {
  if (ptr == 0 || !g_initialized || g_disabled || !g_allocs)
    return;
  pthread_mutex_lock(&g_lock);
  for (uint32_t i = 0; i < g_alloc_count; ++i) {
    if (g_allocs[i].live && g_allocs[i].base == ptr) {
      g_allocs[i].live = 0;
      break;
    }
  }
  pthread_mutex_unlock(&g_lock);
}

void fua_rt_loop_enter(int32_t loop_idx, int64_t lb, int64_t ub, int64_t step) {
  fua_ensure_init();
  if (g_disabled || loop_idx < 0 || loop_idx >= g_loops_cap)
    return;

  uint64_t t0 = fua_now_ns();
  int64_t trip = compute_trip_count(lb, ub, step);

  int32_t ctx_procs[FUA_MAX_CTX_DEPTH];
  int32_t ctx_depth = 0;
  uint64_t ctx_hash = hash_proc_stack(ctx_procs, &ctx_depth);

  int32_t ctx_slot = -1;
  pthread_mutex_lock(&g_lock);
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
  pthread_mutex_unlock(&g_lock);

  if (tl_loop_depth < FUA_LOOP_STACK_MAX) {
    tl_loop_stack[tl_loop_depth].loop_idx = loop_idx;
    tl_loop_stack[tl_loop_depth].start_ns = t0;
    tl_loop_stack[tl_loop_depth].ctx_slot = ctx_slot;
    tl_loop_depth++;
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
  tl_loop_depth = match;

  pthread_mutex_lock(&g_lock);
  g_loops[loop_idx].wall_ns += elapsed;
  if (ctx_slot >= 0 && ctx_slot < g_loops[loop_idx].num_ctxs)
    g_loops[loop_idx].ctxs[ctx_slot].wall_ns += elapsed;
  pthread_mutex_unlock(&g_lock);
}

void fua_rt_record_arg(int32_t loop_idx, int32_t slot, uintptr_t base_addr,
                       int64_t total_elems, int32_t elem_bytes, int32_t rank,
                       const int64_t *dims) {
  fua_ensure_init();
  if (g_disabled || loop_idx < 0 || loop_idx >= g_loops_cap || slot < 0 ||
      slot >= FUA_MAX_ARGS || base_addr == 0)
    return;

  int32_t clamped_rank = rank < 0 ? 0 : (rank > FUA_MAX_DIMS ? FUA_MAX_DIMS : rank);
  int64_t clean_dims[FUA_MAX_DIMS];
  for (int32_t d = 0; d < FUA_MAX_DIMS; ++d)
    clean_dims[d] = (d < clamped_rank && dims) ? dims[d] : 0;

  pthread_mutex_lock(&g_lock);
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
  pthread_mutex_unlock(&g_lock);
}

void fua_rt_proc_enter(int32_t proc_idx) {
  fua_ensure_init();
  if (g_disabled || proc_idx < 0 || proc_idx >= g_procs_cap)
    return;

  uint64_t t0 = fua_now_ns();
  int32_t caller =
      (tl_proc_depth > 0) ? tl_proc_stack[tl_proc_depth - 1].proc_idx : -1;

  pthread_mutex_lock(&g_lock);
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
  pthread_mutex_unlock(&g_lock);

  if (tl_proc_depth < FUA_PROC_STACK_MAX) {
    tl_proc_stack[tl_proc_depth].proc_idx = proc_idx;
    tl_proc_stack[tl_proc_depth].start_ns = t0;
    tl_proc_stack[tl_proc_depth].loop_depth_at_entry = tl_loop_depth;
    tl_proc_depth++;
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
  if (tl_loop_depth > entry_ld)
    tl_loop_depth = entry_ld;

  uint64_t elapsed =
      (t1 >= tl_proc_stack[match].start_ns)
          ? (t1 - tl_proc_stack[match].start_ns)
          : 0;
  tl_proc_depth = match;

  pthread_mutex_lock(&g_lock);
  g_procs[proc_idx].wall_ns += elapsed;
  pthread_mutex_unlock(&g_lock);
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
  pthread_mutex_lock(&g_lock);
  if (!g_loops[loop_idx].args[slot].map_probe.probed) {
    g_loops[loop_idx].args[slot].map_probe.probed = 1;
    claimed = 1;
  }
  pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
  }
  if (tl_probe.bitset) {
    free(tl_probe.bitset);
    tl_probe.bitset = NULL;
  }
  tl_probe.active = 0;
}

static void json_write_escaped(FILE *fp, const char *s) {
  fputc('"', fp);
  if (s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
      switch (*p) {
      case '"':
        fputs("\\\"", fp);
        break;
      case '\\':
        fputs("\\\\", fp);
        break;
      case '\n':
        fputs("\\n", fp);
        break;
      case '\r':
        fputs("\\r", fp);
        break;
      case '\t':
        fputs("\\t", fp);
        break;
      default:
        if (*p < 0x20)
          fprintf(fp, "\\u%04x", (unsigned)*p);
        else
          fputc((int)*p, fp);
      }
    }
  }
  fputc('"', fp);
}

static void build_output_path(char *buf, size_t cap) {
  const char *env = getenv("FUA_RT_OUT");
  if (!env || env[0] == '\0') {
    snprintf(buf, cap, "fua_runtime_rank%d.json", g_mpi_rank);
    return;
  }
  size_t len = strlen(env);
  int ends_json = (len >= 5 && strcmp(env + len - 5, ".json") == 0);
  if (ends_json) {
    if (g_mpi_rank == 0) {
      snprintf(buf, cap, "%s", env);
    } else {
      snprintf(buf, cap, "%.*s_rank%d.json", (int)(len - 5), env, g_mpi_rank);
    }
    return;
  }
  /* Directory path */
  struct stat st;
  if (stat(env, &st) != 0)
    mkdir(env, 0755);
  if (env[len - 1] == '/')
    snprintf(buf, cap, "%sfua_runtime_rank%d.json", env, g_mpi_rank);
  else
    snprintf(buf, cap, "%s/fua_runtime_rank%d.json", env, g_mpi_rank);
}

void fua_rt_dump_now(void) {
  if (!g_initialized || g_disabled)
    return;

  pthread_mutex_lock(&g_lock);
  if (g_dumped) {
    pthread_mutex_unlock(&g_lock);
    return;
  }
  g_dumped = 1;

  const char *all_ranks = getenv("FUA_RT_ALL_RANKS");
  if (g_mpi_rank != 0 && !(all_ranks && strcmp(all_ranks, "1") == 0)) {
    pthread_mutex_unlock(&g_lock);
    return;
  }

  uint64_t prog_end_ns = fua_now_ns();
  uint64_t total_prog_ns =
      (prog_end_ns >= g_prog_start_ns) ? (prog_end_ns - g_prog_start_ns) : 0;

  char out_path[1024];
  build_output_path(out_path, sizeof(out_path));

  FILE *fp = fopen(out_path, "w");
  if (!fp) {
    fprintf(stderr, "[fua-rt] error: cannot open '%s' for writing: %s\n",
            out_path, strerror(errno));
    pthread_mutex_unlock(&g_lock);
    return;
  }

  int32_t exercised_loops = 0;
  uint64_t tracked_loop_ns = 0;
  for (int32_t i = 0; i < g_loops_cap; ++i) {
    if (g_loops[i].invocations > 0) {
      exercised_loops++;
      tracked_loop_ns += g_loops[i].wall_ns;
    }
  }
  int32_t exercised_procs = 0;
  for (int32_t i = 0; i < g_procs_cap; ++i) {
    if (g_procs[i].invocations > 0)
      exercised_procs++;
  }

  fprintf(fp, "{\n");
  fprintf(fp, "  \"schema_version\": 1,\n");
  fprintf(fp, "  \"project_name\": ");
  json_write_escaped(fp, fua_rt_project_name);
  fprintf(fp, ",\n");
  fprintf(fp, "  \"mpi_rank\": %d,\n", g_mpi_rank);
  fprintf(fp, "  \"pid\": %ld,\n", (long)getpid());
  fprintf(fp, "  \"total_program_wall_ns\": %" PRIu64 ",\n", total_prog_ns);
  fprintf(fp, "  \"total_tracked_loop_wall_ns\": %" PRIu64 ",\n",
          tracked_loop_ns);
  fprintf(fp, "  \"instrumented_loops\": %d,\n", g_loops_cap);
  fprintf(fp, "  \"exercised_loops\": %d,\n", exercised_loops);
  fprintf(fp, "  \"instrumented_procs\": %d,\n", g_procs_cap);
  fprintf(fp, "  \"exercised_procs\": %d,\n", exercised_procs);

  /* Procedures */
  fprintf(fp, "  \"procedures\": [\n");
  int first_proc = 1;
  for (int32_t i = 0; i < g_procs_cap; ++i) {
    const fua_proc_stat_t *ps = &g_procs[i];
    const fua_rt_proc_meta_t *pm = &fua_rt_proc_table[i];
    if (!first_proc)
      fprintf(fp, ",\n");
    first_proc = 0;
    fprintf(fp, "    {\"proc_idx\": %d, \"sym_name\": ", i);
    json_write_escaped(fp, pm->sym_name);
    fprintf(fp, ", \"display_name\": ");
    json_write_escaped(fp, pm->display_name);
    fprintf(fp, ", \"rel_path\": ");
    json_write_escaped(fp, pm->rel_path);
    fprintf(fp, ", \"source_line\": %d, \"invocations\": %" PRIu64
                ", \"wall_ns\": %" PRIu64 ", \"callees\": [",
            pm->source_line, ps->invocations, ps->wall_ns);
    for (int32_t e = 0; e < ps->num_edges; ++e) {
      if (e > 0)
        fprintf(fp, ", ");
      fprintf(fp, "{\"callee_idx\": %d, \"count\": %" PRIu64 "}",
              ps->edges[e].callee_idx, ps->edges[e].count);
    }
    fprintf(fp, "]}");
  }
  fprintf(fp, "\n  ],\n");

  /* Loops */
  fprintf(fp, "  \"loops\": [\n");
  int first_loop = 1;
  for (int32_t i = 0; i < g_loops_cap; ++i) {
    const fua_loop_stat_t *ls = &g_loops[i];
    const fua_rt_loop_meta_t *lm = &fua_rt_loop_table[i];
    if (!first_loop)
      fprintf(fp, ",\n");
    first_loop = 0;
    fprintf(fp, "    {\n");
    fprintf(fp, "      \"loop_idx\": %d,\n", i);
    fprintf(fp, "      \"loop_id\": ");
    json_write_escaped(fp, lm->loop_id);
    fprintf(fp, ",\n");
    fprintf(fp, "      \"enclosing_func\": ");
    json_write_escaped(fp, lm->enclosing_func);
    fprintf(fp, ",\n");
    fprintf(fp, "      \"rel_path\": ");
    json_write_escaped(fp, lm->rel_path);
    fprintf(fp, ",\n");
    fprintf(fp, "      \"source_line\": %d,\n", lm->source_line);
    fprintf(fp, "      \"exercised\": %s,\n",
            ls->invocations > 0 ? "true" : "false");
    fprintf(fp, "      \"invocations\": %" PRIu64 ",\n", ls->invocations);
    fprintf(fp, "      \"total_iters\": %" PRIu64 ",\n", ls->total_iters);
    fprintf(fp, "      \"min_trip\": %" PRId64 ",\n",
            ls->invocations > 0 ? ls->min_trip : 0);
    fprintf(fp, "      \"max_trip\": %" PRId64 ",\n", ls->max_trip);
    fprintf(fp, "      \"wall_ns\": %" PRIu64 ",\n", ls->wall_ns);

    /* Bounds */
    fprintf(fp, "      \"bounds\": [");
    for (int32_t b = 0; b < ls->num_bounds; ++b) {
      if (b > 0)
        fprintf(fp, ", ");
      fprintf(fp,
              "{\"lb\": %" PRId64 ", \"ub\": %" PRId64 ", \"step\": %" PRId64
              ", \"trip\": %" PRId64 ", \"count\": %" PRIu64 "}",
              ls->bounds[b].lb, ls->bounds[b].ub, ls->bounds[b].step,
              ls->bounds[b].trip, ls->bounds[b].count);
    }
    fprintf(fp, "],\n");

    /* Call contexts */
    fprintf(fp, "      \"call_contexts\": [");
    for (int32_t c = 0; c < ls->num_ctxs; ++c) {
      if (c > 0)
        fprintf(fp, ", ");
      fprintf(fp, "{\"invocations\": %" PRIu64 ", \"wall_ns\": %" PRIu64
                  ", \"stack\": [",
              ls->ctxs[c].invocations, ls->ctxs[c].wall_ns);
      for (int32_t k = 0; k < ls->ctxs[c].depth; ++k) {
        if (k > 0)
          fprintf(fp, ", ");
        int32_t pid = ls->ctxs[c].procs[k];
        if (pid >= 0 && pid < g_procs_cap)
          json_write_escaped(fp, fua_rt_proc_table[pid].display_name);
        else
          fprintf(fp, "\"proc_%d\"", pid);
      }
      fprintf(fp, "]}");
    }
    fprintf(fp, "],\n");

    /* Arguments */
    fprintf(fp, "      \"args\": [");
    int first_arg = 1;
    int32_t nargs = lm->num_args < FUA_MAX_ARGS ? lm->num_args : FUA_MAX_ARGS;
    for (int32_t a = 0; a < nargs; ++a) {
      const fua_arg_slot_t *as = &ls->args[a];
      if (as->num_obs == 0 && !as->map_probe.valid)
        continue;
      if (!first_arg)
        fprintf(fp, ", ");
      first_arg = 0;
      const fua_rt_arg_meta_t *am = &lm->args[a];
      fprintf(fp, "{\"slot\": %d, \"local_expr\": ", a);
      json_write_escaped(fp, am->local_expr);
      fprintf(fp, ", \"target_name\": ");
      json_write_escaped(fp, am->target_name);
      fprintf(fp, ", \"target_key\": ");
      json_write_escaped(fp, am->target_key);
      fprintf(fp, ", \"is_map\": %s, \"observations\": [",
              am->is_map ? "true" : "false");
      for (int32_t o = 0; o < as->num_obs; ++o) {
        const fua_arg_obs_t *ob = &as->obs[o];
        if (o > 0)
          fprintf(fp, ", ");
        fprintf(fp,
                "{\"addr\": \"0x%" PRIxPTR "\", \"addr_u64\": %" PRIu64
                ", \"total_elems\": %" PRId64 ", \"elem_bytes\": %d"
                ", \"rank\": %d, \"dims\": [",
                ob->addr, (uint64_t)ob->addr, ob->total_elems, ob->elem_bytes,
                ob->rank);
        for (int32_t d = 0; d < ob->rank; ++d) {
          if (d > 0)
            fprintf(fp, ", ");
          fprintf(fp, "%" PRId64, ob->dims[d]);
        }
        fprintf(fp, "], \"count\": %" PRIu64, ob->count);
        if (ob->alloc_id != 0) {
          fprintf(fp,
                  ", \"alloc_id\": %" PRIu64 ", \"alloc_base_u64\": %" PRIu64
                  ", \"alloc_bytes\": %" PRIu64 ", \"alloc_offset\": %" PRIu64,
                  ob->alloc_id, (uint64_t)ob->alloc_base, ob->alloc_bytes,
                  ob->alloc_offset);
        }
        fprintf(fp, "}");
      }
      fprintf(fp, "]");
      if (as->map_probe.valid) {
        const fua_map_probe_t *mp = &as->map_probe;
        fprintf(fp,
                ", \"map_probe\": {\"rank\": %d, \"count\": %" PRId64
                ", \"min_val\": %" PRId64 ", \"max_val\": %" PRId64
                ", \"has_negative\": %s, \"has_zero\": %s"
                ", \"all_unique\": %s, \"is_permutation\": %s}",
                mp->rank, mp->count, mp->min_val, mp->max_val,
                mp->has_negative ? "true" : "false",
                mp->has_zero ? "true" : "false",
                mp->all_unique ? "true" : "false",
                mp->is_permutation ? "true" : "false");
      }
      fprintf(fp, "}");
    }
    fprintf(fp, "]\n");
    fprintf(fp, "    }");
  }
  fprintf(fp, "\n  ]\n");
  fprintf(fp, "}\n");
  fclose(fp);

  fprintf(stderr,
          "[fua-rt] Wrote runtime profile -> %s (%d/%d loops exercised, "
          "%.2f ms tracked loop time)\n",
          out_path, exercised_loops, g_loops_cap,
          (double)tracked_loop_ns / 1.0e6);

  pthread_mutex_unlock(&g_lock);
}

__attribute__((destructor)) static void fua_rt_fini(void) {
  fua_rt_dump_now();
}
