# Assessing a conversion

All steps work on a copy of the source and leave the original untouched. Results are deterministic: the same input gives byte-identical reports.

The commands use the container and the directories of [APPTAINER.md](APPTAINER.md); `fua` is only a shorthand here:

```bash
export SRC_DIR=/path/to/source OUT_DIR=/path/to/output STAGED_DIR=/path/to/instrumented_src
export SIF=/path/to/umesh-analysis.sif
mkdir -p "$OUT_DIR" "$STAGED_DIR"
fua() { apptainer exec --cleanenv --containall \
  --bind "${SRC_DIR}:/work/src:ro,${OUT_DIR}:/work/out,${STAGED_DIR}:/work/staged" "$SIF" "$@"; }
```

Without the container, call the tools directly and use your own paths instead of `/work/...`.

## 1. Static report

```bash
fua fua-extract scan /work/src --out-dir /work/out/extract --project-name MyCode   # flags: APPTAINER.md
fua fua-analyze --manifest /work/out/extract/project.fua.json --out-dir /work/out/report
```

`report/codebase_aspects.md` (and `.json`) holds only counts, percentages and fixed vocabulary, with no names, paths or literals from the code. It lists what each loop needs before it can be converted, the diagnostics that block most loops, how loops name their data, CSR loops, and MPI and procedure-pointer use.

| Remedy | Meaning |
|---|---|
| `none` | an OP2 loop as written |
| `automatic` | the converter can rewrite it (double indirection, runtime component, permutations) |
| `library_feature` | needs variable arity or arg-min |
| `check_data` | legal if a map is injective or a shifted index is harmless |
| `analyzer_gap` | the analyzer could not resolve something |
| `source_change` | the source has to change (I/O, allocation, procedure pointers) |
| `keep_outside` | order dependent |
| `driver` | only calls other loops |

## 2. Profile

```bash
fua fua-instrument --src /work/src --map /work/out/report/codebase_map.json --out-dir /work/staged --force

# On the host, with the compilers of your application. The script is in the staged copy:
FC=ftn CC=cc "${STAGED_DIR}/fua_rt/build_fua_rt.sh"
# Build the application in ${STAGED_DIR}, adding
#   compile: -I${STAGED_DIR}/fua_rt
#   link:    ${STAGED_DIR}/fua_rt/libfua_rt.a -lpthread

mkdir -p "${OUT_DIR}/runtime"
FUA_RT_OUT="${OUT_DIR}/runtime" srun ./your_app

fua fua-analyze --manifest /work/out/extract/project.fua.json \
  --runtime-profile /work/out/runtime/fua_runtime_rank0.json --out-dir /work/out/report_fused
```

The tables in `report_fused/codebase_aspects.md` now carry the share of run time. Times exclude nested loops and called procedures.

**CSR loops.** `csr_loops` in the map says whether a row loop can become an edge loop and what that does to the operation count. The count comes from evaluating the loop body for a pair (i,k) in both orientations. The profile adds whether the graph is symmetric and whether the values are.

| Verdict | Meaning |
|---|---|
| `edge_loop_saves_flops` | both directions share work |
| `edge_loop_saves_flops_if_values` / `_observed` | only if a value array is (anti)symmetric / and it was in the run |
| `edge_loop_same_flops` | convertible; no arithmetic saved |
| `entry_loop` | a direct loop over the nonzeros |
| `keep_in_solver` | a recurrence |
| `already_edge_loop` | visits each pair once |
| `inspect` | not decided; `why_other` or `why_not_evaluated` says why |

Every loop with `E_VARIABLE_ARITY_CSR` has an entry for each inner loop concerned. `row_form: unmatched` marks those whose bounds are not `row(i)`-like, for example because the row number comes from another array. The same source loop can appear several times in `loops` (once per call context) but only once here.

Flop counts ignore memory effects and the cost of colouring or atomics.

## 3. Ownership rehearsal

Finds where `host_begin`/`host_end` belong, before converting anything. Convertible loops act as the device: an array they write is closed to the host, and the next host access traps, is recorded and let through. Results do not change.

```bash
fua fua-instrument --src /work/src --map /work/out/report_fused/codebase_map.json \
  --out-dir /work/staged --force --all-procs
# Build the runtime and the application as before, and add -Wl,--export-dynamic when linking

mkdir -p "${OUT_DIR}/ownership"
FUA_RT_OUT="${OUT_DIR}/ownership" FUA_RT_OWNERSHIP=1 \
  LD_PRELOAD="${STAGED_DIR}/fua_rt/libfua_rt_preload.so" ./your_app

fua bash -c 'fua_ownership.py /work/out/ownership/fua_ownership_rank*.json --out-dir /work/out/ownership'
```

The container has no `addr2line` and cannot see the executable, so procedures are named but source lines are not. To get the lines, run `tools/fua-ownership/fua_ownership.py` of this repository on the host (Python 3.8 or later).

`ownership_summary.md` has counts only. `ownership.md` names the procedures and arrays, and lists loops that touched arrays missing from their declaration.

Limits:

- Only code that runs is seen. Combine records from several inputs.
- Heap arrays of at least one page are covered. Static, stack and small arrays are listed as outside the check.
- Buffers passed to file I/O are handled. MPI calls are not: with some transports a send from a closed array fails or bypasses the protection. Call `fua_rt_own_touch(buf, bytes, write)` before them.
- One thread per process, dynamically linked executable, Linux.
- An array is named after the first loop that used its memory, and components by type.

## 4. Comparing two builds loop by loop

```bash
mkdir -p "${OUT_DIR}"/trace_{ref,ref2,new}
FUA_RT_OUT="${OUT_DIR}/trace_ref"  FUA_RT_TRACE=1 ./app_ref
FUA_RT_OUT="${OUT_DIR}/trace_ref2" FUA_RT_TRACE=1 ./app_ref    # to find what is not reproducible
FUA_RT_OUT="${OUT_DIR}/trace_new"  FUA_RT_TRACE=1 ./app_new

fua fua_trace_diff.py --table /work/staged/fua_rt/fua_rt_table.c \
  /work/out/trace_ref/fua_trace_rank0.bin /work/out/trace_new/fua_trace_rank0.bin \
  --repeat /work/out/trace_ref2/fua_trace_rank0.bin
```

Reports the first loop, array and execution whose result differs bitwise, and the largest differences in norms. Both programs must contain the same instrumented loops. Use the same compiler and flags on both sides: contraction to FMA alone changes many results.
