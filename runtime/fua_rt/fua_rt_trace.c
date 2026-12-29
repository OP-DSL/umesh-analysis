/*===-- fua_rt_trace.c - Fingerprint of what every loop wrote ----*- C -*-===*\
 *
 * FUA_RT_TRACE=1 ./app writes fua_trace_rank<N>.bin next to the profile. After
 * each loop it appends one record per array the loop may have written. Compare
 * two runs with tools/fua-trace/fua_trace_diff.py to find the first loop whose
 * results differ. The two programs must execute the same instrumented loops.
 *
\*===----------------------------------------------------------------------===*/

#include "fua_rt_own.h"
#include "fua_rt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  int32_t loop, slot;
  int64_t elems;
  uint64_t hash;
  double sum, sum_abs, max_abs; /* 8-byte elements read as reals; else 0 */
} trace_rec_t;

typedef struct {
  int32_t loop, slot, depth, elem_bytes;
  uintptr_t addr;
  int64_t elems;
} pending_t;

enum { MAX_PENDING = 1024 };

int fua_trace_on = 0;
static FILE *g_file = NULL;
static pending_t g_pending[MAX_PENDING];
static int32_t g_npending = 0;

void fua_trace_init(const char *profile_path) {
  const char *e = getenv("FUA_RT_TRACE");
  if (!e || strcmp(e, "1") != 0)
    return;
  char path[1600];
  const char *slash = strrchr(profile_path, '/');
  const char *rank = strstr(slash ? slash : profile_path, "rank");
  int n = rank ? (int)strcspn(rank, ".") : 0;
  snprintf(path, sizeof(path), "%.*sfua_trace_%.*s.bin",
           slash ? (int)(slash - profile_path + 1) : 0, profile_path,
           n ? n : 5, n ? rank : "rank0");
  g_file = fopen(path, "wb");
  fua_trace_on = g_file != NULL;
}

void fua_trace_arg(int32_t loop, int32_t slot, int32_t depth, uintptr_t addr,
                   int64_t elems, int32_t elem_bytes) {
  const fua_rt_loop_meta_t *lm = &fua_rt_loop_table[loop];
  int writes = 0;
  for (int32_t i = 0; i < lm->num_args; ++i)
    if (lm->args[i].slot == slot)
      writes = lm->args[i].writes;
  if (!writes || elems <= 0 || elem_bytes <= 0 || g_npending == MAX_PENDING)
    return;
  pending_t p = {loop, slot, depth, elem_bytes, addr, elems};
  g_pending[g_npending++] = p;
}

static void put(const pending_t *p) {
  trace_rec_t r;
  memset(&r, 0, sizeof(r));
  r.loop = p->loop;
  r.slot = p->slot;
  r.elems = p->elems;
  uint64_t bytes = (uint64_t)p->elems * (uint64_t)p->elem_bytes;
  const unsigned char *c = (const unsigned char *)p->addr;
  uint64_t h = 1469598103934665603ULL, w;
  for (uint64_t i = 0; i + 8 <= bytes; i += 8) {
    memcpy(&w, c + i, 8);
    h = (h ^ w) * 0x9E3779B97F4A7C15ULL;
    h ^= h >> 32;
  }
  w = 0;
  memcpy(&w, c + (bytes & ~7ULL), bytes & 7);
  r.hash = (h ^ w) * 0x9E3779B97F4A7C15ULL;
  if (p->elem_bytes == 8) {
    for (int64_t i = 0; i < p->elems; ++i) {
      double x;
      memcpy(&x, c + 8 * i, 8);
      if (!isfinite(x))
        continue;
      r.sum += x;
      r.sum_abs += fabs(x);
      if (fabs(x) > r.max_abs)
        r.max_abs = fabs(x);
    }
  }
  fwrite(&r, sizeof(r), 1, g_file);
}

/* Loops deeper than `depth` have ended; `loop` ended normally (-1: none). */
void fua_trace_end(int32_t loop, int32_t depth) {
  int32_t first = g_npending;
  while (first > 0 && g_pending[first - 1].depth >= depth)
    first--;
  for (int32_t i = first; i < g_npending; ++i)
    if (g_pending[i].loop == loop)
      put(&g_pending[i]);
  g_npending = first;
}

void fua_trace_close(void) {
  if (g_file)
    fclose(g_file);
  g_file = NULL;
  fua_trace_on = 0;
}
