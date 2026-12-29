# Assessing a conversion

All steps work on a copy of the source and leave the original untouched. Results are deterministic: the same input gives byte-identical reports.

## 1. Static report

```bash
fua-extract scan SRC --out-dir ext ...            # as in the README
fua-analyze --manifest ext/project.fua.json --out-dir rep
```

`rep/codebase_aspects.md` (and `.json`) holds only counts, percentages and fixed vocabulary, with no names, paths or literals from the code. It lists what each loop needs before it can be converted, the diagnostics that block most loops, how loops name their data, CSR loops, and MPI and procedure-pointer use.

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
fua-instrument --src SRC --map rep/codebase_map.json --out-dir inst
FC=... CC=... inst/fua_rt/build_fua_rt.sh          # then build inst with the flags it prints
FUA_RT_OUT=rt ./app
fua-analyze --manifest ext/project.fua.json --runtime-profile rt/fua_runtime_rank0.json --out-dir fused
```

The tables in `fused/codebase_aspects.md` now carry the share of run time. Times exclude nested loops and called procedures.

**CSR loops.** `csr_loops` in the map says whether a row loop can become an edge loop and what that does to the operation count. The count comes from evaluating the loop body for a pair (i,k) in both orientations. The profile adds whether the graph is symmetric and whether the values are.

| Verdict | Meaning |
|---|---|
| `edge_loop_saves_flops` | both directions share work |
| `edge_loop_saves_flops_if_values` / `_observed` | only if a value array is (anti)symmetric / and it was in the run |
| `edge_loop_same_flops` | convertible; no arithmetic saved |
| `entry_loop` | a direct loop over the nonzeros |
| `keep_in_solver` | a recurrence |
| `already_edge_loop` | visits each pair once |

Flop counts ignore memory effects and the cost of colouring or atomics.

## 3. Ownership rehearsal

Finds where `host_begin`/`host_end` belong, before converting anything. Convertible loops act as the device: an array they write is closed to the host, and the next host access traps, is recorded and let through. Results do not change.

```bash
fua-instrument --src SRC --map fused/codebase_map.json --out-dir inst --all-procs
# build as before, linking with -Wl,--export-dynamic
FUA_RT_OUT=own FUA_RT_OWNERSHIP=1 LD_PRELOAD=inst/fua_rt/libfua_rt_preload.so ./app
fua_ownership.py own/fua_ownership_rank*.json --out-dir own
```

`ownership_summary.md` has counts only. `ownership.md` names the procedures and arrays, and lists loops that touched arrays missing from their declaration.

Limits:

- Only code that runs is seen. Combine records from several inputs.
- Heap arrays of at least one page are covered. Static, stack and small arrays are listed as outside the check.
- Buffers passed to file I/O are handled. MPI calls are not: with some transports a send from a closed array fails or bypasses the protection. Call `fua_rt_own_touch(buf, bytes, write)` before them.
- One thread per process, dynamically linked executable, Linux.
- An array is named after the first loop that used its memory, and components by type.

## 4. Comparing two builds loop by loop

```bash
FUA_RT_OUT=a FUA_RT_TRACE=1 ./app_ref
FUA_RT_OUT=a2 FUA_RT_TRACE=1 ./app_ref             # to find what is not reproducible
FUA_RT_OUT=b FUA_RT_TRACE=1 ./app_new
fua_trace_diff.py --table inst/fua_rt/fua_rt_table.c a/fua_trace_rank0.bin b/fua_trace_rank0.bin --repeat a2/fua_trace_rank0.bin
```

Reports the first loop, array and execution whose result differs bitwise, and the largest differences in norms. Both programs must contain the same instrumented loops. Use the same compiler and flags on both sides: contraction to FMA alone changes many results.
