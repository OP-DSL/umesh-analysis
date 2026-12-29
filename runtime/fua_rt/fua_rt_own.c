/*===-- fua_rt_own.c - Data-ownership rehearsal ------------------*- C -*-===*\
 *
 * FUA_RT_OWNERSHIP=1 LD_PRELOAD=.../libfua_rt_preload.so ./app
 *
 * Pretends that every convertible loop runs on a device. An array such a loop
 * writes becomes inaccessible to the host (mprotect); the first host access in
 * each code region traps, is recorded, and is let through. The program computes
 * its normal results, and the record lists where host_begin/host_end belong.
 * Accesses a device loop makes without having declared them are listed too.
 *
 * Whole pages must belong to one array, so only heap arrays of at least
 * FUA_OWN_MIN_BYTES are covered (the preload library isolates them). Meant for
 * one thread per process.
 *
\*===----------------------------------------------------------------------===*/

#define _GNU_SOURCE
#include "fua_rt_own.h"
#include "fua_rt.h"

#include <execinfo.h>
#include <link.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

enum { FULL_VISITS = 64 };
enum { MAX_TOUCHED = 512, MAX_SITES = 16384, MAX_FRAMES = 24 };

typedef struct {
  uintptr_t base;
  uint64_t bytes;     /* whole pages */
  const char *name;   /* NULL until a device loop has used it */
  uint8_t host_valid, dev_valid;
  uint8_t prot;       /* current page protection */
  uint8_t open;       /* on the open list */
} own_rec_t;

typedef struct {
  int32_t proc, loop; /* host region, or the device loop at fault */
  const char *name;
  uint8_t kind;       /* see KIND */
  uint64_t traps, transfers;
  int32_t nframes;
  void *frames[MAX_FRAMES];
} own_site_t;

enum { HOST_READ, HOST_WRITE, UNDECLARED_READ, UNDECLARED_WRITE, UNCHECKED,
       NOT_ISOLATED };
static const char *const KIND[] = {"host_read", "host_write", "undeclared_read",
                                   "undeclared_write", "unchecked", "not_isolated"};

int fua_own_on = 0;
static own_rec_t **g_rec = NULL; /* sorted by base */
static int64_t g_nrec = 0, g_cap = 0;
static own_rec_t *g_open[MAX_TOUCHED];
static int32_t g_nopen = 0;
static own_rec_t *g_dev[MAX_TOUCHED];
static uint8_t g_dev_dirty[MAX_TOUCHED];
static int32_t g_ndev = 0;
static int32_t g_dev_loop = -1, g_dev_depth = 0;
static own_site_t *g_sites = NULL;
static uint32_t *g_visits = NULL; /* per procedure, then per loop */
static int32_t g_nsites = 0, g_sites_lost = 0;
static uint64_t g_traps, g_mprotects, g_up, g_up_bytes, g_down, g_down_bytes;
static uint64_t g_dev_runs, g_isolated;
static struct sigaction g_prev_segv;

static void set_prot(own_rec_t *r, int prot) {
  if (r->prot == prot)
    return;
  g_mprotects++;
  if (mprotect((void *)r->base, r->bytes, prot) == 0)
    r->prot = (uint8_t)prot;
}

static int64_t first_after(uintptr_t addr) { /* first record with base > addr */
  int64_t lo = 0, hi = g_nrec;
  while (lo < hi) {
    int64_t mid = (lo + hi) / 2;
    if (g_rec[mid]->base > addr)
      hi = mid;
    else
      lo = mid + 1;
  }
  return lo;
}

static own_rec_t *find_rec(uintptr_t addr) {
  int64_t i = first_after(addr) - 1;
  if (i < 0 || addr >= g_rec[i]->base + g_rec[i]->bytes)
    return NULL;
  return g_rec[i];
}

static void record_site(const char *name, int kind, int transfer) {
  int32_t loop, proc;
  fua_own_region(&proc, &loop);
  if (g_dev_loop >= 0)
    loop = g_dev_loop;
  uint64_t h = (uint64_t)(uintptr_t)name * 31 + (uint32_t)(proc + 1);
  h = (h * 1000003 + (uint32_t)(loop + 1)) * 1000003 + (uint32_t)kind;
  h ^= h >> 29;
  for (uint32_t n = 0; n < MAX_SITES; ++n) {
    own_site_t *s = &g_sites[(h + n) % MAX_SITES];
    if (!s->name) {
      if (g_nsites >= MAX_SITES * 3 / 4)
        break;
      g_nsites++;
      s->proc = proc;
      s->loop = loop;
      s->name = name;
      s->kind = (uint8_t)kind;
      s->nframes = kind == NOT_ISOLATED ? 0 : backtrace(s->frames, MAX_FRAMES);
    } else if (s->name != name || s->proc != proc || s->loop != loop ||
               s->kind != kind) {
      continue;
    }
    s->traps++;
    s->transfers += (uint64_t)transfer;
    return;
  }
  g_sites_lost++;
}

static void dev_touch(own_rec_t *r, int dirty) {
  for (int32_t i = 0; i < g_ndev; ++i)
    if (g_dev[i] == r) {
      g_dev_dirty[i] |= (uint8_t)dirty;
      return;
    }
  if (g_ndev < MAX_TOUCHED) {
    g_dev[g_ndev] = r;
    g_dev_dirty[g_ndev++] = (uint8_t)dirty;
  }
}

/* The access is about to happen: note it and make the pages accessible. */
static void access_rec(own_rec_t *r, int write) {
  g_traps++;
  if (g_dev_loop >= 0) {
    int known = fua_rt_loop_table[g_dev_loop].unhooked > 0;
    record_site(r->name,
                known   ? UNCHECKED
                : write ? UNDECLARED_WRITE
                        : UNDECLARED_READ,
                0);
    dev_touch(r, write);
  } else {
    int down = !r->host_valid;
    record_site(r->name, write ? HOST_WRITE : HOST_READ, down);
    if (down) {
      g_down++;
      g_down_bytes += r->bytes;
      r->host_valid = 1;
    }
    if (write)
      r->dev_valid = 0;
    if (!r->open && g_nopen < MAX_TOUCHED) {
      r->open = 1;
      g_open[g_nopen++] = r;
    }
  }
  set_prot(r, write ? PROT_READ | PROT_WRITE : PROT_READ);
}

static void on_segv(int sig, siginfo_t *info, void *uc) {
  own_rec_t *r = find_rec((uintptr_t)info->si_addr);
  if (!r || !r->name || r->prot == (PROT_READ | PROT_WRITE)) {
    sigaction(SIGSEGV, &g_prev_segv, NULL); /* not ours: fault again */
    return;
  }
  int write;
#if defined(__x86_64__)
  write = (((ucontext_t *)uc)->uc_mcontext.gregs[REG_ERR] & 2) != 0;
#else
  write = r->prot == PROT_READ; /* a write to a closed page traps twice */
  (void)uc;
#endif
  (void)sig;
  access_rec(r, write);
}

void fua_own_init(void) {
  const char *e = getenv("FUA_RT_OWNERSHIP");
  if (!e || strcmp(e, "1") != 0)
    return;
  void *warm[2];
  backtrace(warm, 2); /* loads libgcc now rather than inside the handler */
  g_sites = (own_site_t *)calloc(MAX_SITES, sizeof(own_site_t));
  g_visits = (uint32_t *)calloc(
      (size_t)fua_rt_num_procs + (size_t)fua_rt_num_loops + 2, sizeof(uint32_t));
  if (!g_sites || !g_visits)
    return;
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = on_segv;
  sa.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, &g_prev_segv);
  fua_own_on = 1;
}

/* The Fortran runtime installs its own SIGSEGV handler in main(). */
static void keep_handler(void) {
  struct sigaction cur;
  if (sigaction(SIGSEGV, NULL, &cur) != 0 || cur.sa_sigaction == on_segv)
    return;
  g_prev_segv = cur;
  memset(&cur, 0, sizeof(cur));
  cur.sa_sigaction = on_segv;
  cur.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigemptyset(&cur.sa_mask);
  sigaction(SIGSEGV, &cur, NULL);
}

void fua_own_alloc(uintptr_t p, uint64_t bytes) {
  if (!fua_own_on || bytes < FUA_OWN_MIN_BYTES || (p & 4095))
    return;
  if (g_nrec == g_cap) {
    int64_t cap = g_cap ? 2 * g_cap : 1024;
    own_rec_t **n = (own_rec_t **)realloc(g_rec, (size_t)cap * sizeof(*n));
    if (!n)
      return;
    g_rec = n;
    g_cap = cap;
  }
  own_rec_t *r = (own_rec_t *)calloc(1, sizeof(*r));
  if (!r)
    return;
  r->base = p;
  r->bytes = (bytes + 4095) & ~(uint64_t)4095;
  r->host_valid = 1;
  r->prot = PROT_READ | PROT_WRITE;
  int64_t i = first_after(p);
  memmove(g_rec + i + 1, g_rec + i, (size_t)(g_nrec - i) * sizeof(*g_rec));
  g_rec[i] = r;
  g_nrec++;
  g_isolated++;
}

void fua_own_free(uintptr_t p) {
  if (!fua_own_on || (p & 4095))
    return;
  own_rec_t *r = find_rec(p);
  if (!r || r->base != p)
    return;
  set_prot(r, PROT_READ | PROT_WRITE);
  for (int32_t i = 0; i < g_nopen; ++i)
    if (g_open[i] == r)
      g_open[i--] = g_open[--g_nopen];
  for (int32_t i = 0; i < g_ndev; ++i)
    if (g_dev[i] == r) {
      g_dev[i] = g_dev[--g_ndev];
      g_dev_dirty[i--] = g_dev_dirty[g_ndev];
    }
  int64_t i = first_after(p) - 1;
  memmove(g_rec + i, g_rec + i + 1, (size_t)(g_nrec - i - 1) * sizeof(*g_rec));
  g_nrec--;
  free(r);
}

/* A new code region starts: trap its accesses again. Ownership is tracked
 * without this (a device loop always closes what it wrote); it serves to list
 * the sites, so a region that keeps being entered is only sampled
 * (visits 1024, 2048, 4096, ...). */
static void new_region(int always) {
  if (g_dev_loop >= 0 || g_nopen == 0)
    return;
  int32_t proc, loop;
  fua_own_region(&proc, &loop);
  uint32_t *visits =
      &g_visits[loop >= 0 ? fua_rt_num_procs + 1 + loop : proc + 1];
  uint32_t n = (*visits)++;
  if (!always && n >= FULL_VISITS && (n & (n - 1)) != 0)
    return;
  for (int32_t i = 0; i < g_nopen; ++i) {
    g_open[i]->open = 0;
    set_prot(g_open[i], PROT_NONE);
  }
  g_nopen = 0;
}

void fua_own_loop_begin(int32_t loop, int32_t depth) {
  if (g_dev_loop >= 0)
    return;
  new_region(fua_rt_loop_table[loop].device);
  if (!fua_rt_loop_table[loop].device)
    return;
  keep_handler();
  g_dev_loop = loop;
  g_dev_depth = depth;
  g_dev_runs++;
}

/* Called with the number of loops still active. */
void fua_own_loop_end(int32_t depth) {
  if (g_dev_loop < 0 || depth > g_dev_depth) {
    new_region(0);
    return;
  }
  for (int32_t i = 0; i < g_ndev; ++i) {
    own_rec_t *r = g_dev[i];
    if (g_dev_dirty[i]) {
      r->dev_valid = 1;
      r->host_valid = 0;
    }
    set_prot(r, PROT_NONE);
  }
  g_ndev = 0;
  g_dev_loop = -1;
}

void fua_own_arg(int32_t loop, int32_t slot, uintptr_t addr, uint64_t bytes) {
  if (loop != g_dev_loop)
    return;
  const fua_rt_loop_meta_t *lm = &fua_rt_loop_table[loop];
  const fua_rt_arg_meta_t *am = NULL;
  for (int32_t i = 0; i < lm->num_args && !am; ++i)
    if (lm->args[i].slot == slot)
      am = &lm->args[i];
  if (!am)
    return;
  own_rec_t *r = find_rec(addr);
  if (!r) {
    if (bytes >= FUA_OWN_MIN_BYTES)
      record_site(am->target_name, NOT_ISOLATED, 0);
    return;
  }
  if (!r->name)
    r->name = am->target_name;
  if (!r->dev_valid) {
    g_up++;
    g_up_bytes += r->bytes;
    r->dev_valid = 1;
  }
  dev_touch(r, am->writes);
  if (am->writes)
    set_prot(r, PROT_READ | PROT_WRITE);
  else if (r->prot == PROT_NONE || r->prot == (PROT_READ | PROT_WRITE)) {
    int32_t i = 0;
    while (g_dev[i] != r)
      ++i;
    set_prot(r, g_dev_dirty[i] ? PROT_READ | PROT_WRITE : PROT_READ);
  }
}

/* For buffers handed to the kernel or MPI, which fail instead of trapping. */
void fua_rt_own_touch(const void *buf, uint64_t bytes, int32_t write) {
  if (!fua_own_on || bytes == 0)
    return;
  uintptr_t a = (uintptr_t)buf, e = a + bytes;
  int64_t i = first_after(a) - 1;
  for (i = i < 0 ? 0 : i; i < g_nrec && g_rec[i]->base < e; ++i) {
    own_rec_t *r = g_rec[i];
    if (r->base + r->bytes <= a || !r->name)
      continue;
    if (r->prot == PROT_NONE || (write && r->prot == PROT_READ))
      access_rec(r, write);
  }
}

static void put_str(FILE *f, const char *s) {
  fputc('"', f);
  for (; *s; ++s) {
    if (*s == '"' || *s == '\\')
      fputc('\\', f);
    if ((unsigned char)*s >= 32)
      fputc(*s, f);
  }
  fputc('"', f);
}

typedef struct {
  uintptr_t pc, offset;
  const char *file;
} own_module_t;

static int find_module(struct dl_phdr_info *info, size_t size, void *data) {
  own_module_t *m = (own_module_t *)data;
  (void)size;
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    uintptr_t lo = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr;
    if (info->dlpi_phdr[i].p_type != PT_LOAD || m->pc < lo ||
        m->pc >= lo + info->dlpi_phdr[i].p_memsz)
      continue;
    m->offset = m->pc - info->dlpi_addr;
    m->file = info->dlpi_name[0] ? info->dlpi_name : "/proc/self/exe";
    return 1;
  }
  return 0;
}

static void put_frames(FILE *f, const own_site_t *s, const char *exe) {
  const char *sep = "";
  for (int32_t i = 0; i < s->nframes; ++i) {
    own_module_t m = {(uintptr_t)s->frames[i], 0, NULL};
    if (!dl_iterate_phdr(find_module, &m))
      continue;
    fprintf(f, "%s[", sep);
    put_str(f, m.file[0] == '/' && strcmp(m.file, "/proc/self/exe") == 0 ? exe
                                                                      : m.file);
    fprintf(f, ", \"0x%llx\"]", (unsigned long long)m.offset);
    sep = ", ";
  }
}

void fua_own_dump(const char *profile_path) {
  if (!fua_own_on)
    return;
  fua_own_on = 0;
  for (int64_t i = 0; i < g_nrec; ++i)
    set_prot(g_rec[i], PROT_READ | PROT_WRITE);
  char path[1600];
  const char *slash = strrchr(profile_path, '/');
  const char *rank = strstr(slash ? slash : profile_path, "rank");
  snprintf(path, sizeof(path), "%.*sfua_ownership_%s",
           slash ? (int)(slash - profile_path + 1) : 0, profile_path,
           rank ? rank : "rank0.json");
  FILE *f = fopen(path, "w");
  if (!f)
    return;
  char exe[1024];
  ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  exe[len > 0 ? len : 0] = '\0';
  int64_t dats = 0;
  for (int64_t i = 0; i < g_nrec; ++i)
    dats += g_rec[i]->name != NULL;
  fprintf(f,
          "{\"schema_version\": 1, \"device_loop_runs\": %llu, "
          "\"live_device_arrays\": %lld, \"traps\": %llu, \"mprotects\": %llu,\n"
          " \"uploads\": %llu, \"upload_bytes\": %llu, \"downloads\": %llu, "
          "\"download_bytes\": %llu, \"sites_lost\": %d,\n \"sites\": [",
          (unsigned long long)g_dev_runs, (long long)dats,
          (unsigned long long)g_traps, (unsigned long long)g_mprotects,
          (unsigned long long)g_up, (unsigned long long)g_up_bytes,
          (unsigned long long)g_down, (unsigned long long)g_down_bytes,
          g_sites_lost);
  const char *sep = "\n";
  for (int32_t i = 0; i < MAX_SITES; ++i) {
    const own_site_t *s = &g_sites[i];
    if (!s->name)
      continue;
    fprintf(f, "%s  {\"kind\": \"%s\", \"array\": ", sep, KIND[s->kind]);
    put_str(f, s->name);
    fprintf(f, ", \"proc\": ");
    put_str(f, s->proc >= 0 ? fua_rt_proc_table[s->proc].display_name : "");
    fprintf(f, ", \"loop\": ");
    if (s->loop >= 0) {
      char where[1200];
      snprintf(where, sizeof(where), "%s:%d", fua_rt_loop_table[s->loop].rel_path,
               fua_rt_loop_table[s->loop].source_line);
      put_str(f, where);
    } else {
      put_str(f, "");
    }
    fprintf(f, ", \"traps\": %llu, \"transfers\": %llu, \"frames\": [",
            (unsigned long long)s->traps, (unsigned long long)s->transfers);
    put_frames(f, s, exe);
    fprintf(f, "]}");
    sep = ",\n";
  }
  fprintf(f, "\n ]}\n");
  fclose(f);
  fprintf(stderr, "[fua-rt] Wrote ownership record -> %s\n", path);
  if (!g_isolated)
    fprintf(stderr, "[fua-rt] warning: no arrays were isolated; set LD_PRELOAD "
                    "to libfua_rt_preload.so and link with "
                    "-Wl,--export-dynamic\n");
}
