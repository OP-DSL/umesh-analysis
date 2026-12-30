# Running `umesh-analysis` with Apptainer / Singularity

Running `umesh-analysis` inside an **Apptainer** (formerly **Singularity**) container requires **no LLVM/MLIR/Flang installation and no root privileges** on the target machine, making it the recommended workflow for HPC clusters and air-gapped proprietary environments.

> **Apptainer vs. Singularity:** Every command below works identically with `singularity` in place of `apptainer` (and `SINGULARITY_*` in place of `APPTAINER_*`).

---

## 1. Obtain the `.sif` Container Image

Choose whichever option fits your network environment.

### Option A — Pull Prebuilt Image from GHCR (Fastest, Recommended)

On any node with internet access:

```bash
# Optional on HPC clusters with small $HOME quotas: redirect cache/temp to scratch
export APPTAINER_CACHEDIR="${SCRATCH:-/tmp}/apptainer_cache"
export APPTAINER_TMPDIR="${SCRATCH:-/tmp}/apptainer_tmp"
mkdir -p "$APPTAINER_CACHEDIR" "$APPTAINER_TMPDIR"

apptainer pull umesh-analysis.sif docker://ghcr.io/op-dsl/umesh-analysis:latest
```

To pin an immutable release tag or commit SHA instead of `latest`:
```bash
apptainer pull umesh-analysis.sif docker://ghcr.io/op-dsl/umesh-analysis:sha-<short-sha>
```

### Option B — Transfer to an Air-Gapped / Offline Machine

1. Pull (or build) `umesh-analysis.sif` on an internet-connected machine using Option A or C.
   Alternatively, convert a locally saved Docker image tarball:
   ```bash
   # On connected host:
   docker pull ghcr.io/op-dsl/umesh-analysis:latest
   docker save ghcr.io/op-dsl/umesh-analysis:latest -o umesh-analysis-docker.tar
   # Convert to .sif (either before or after transferring the .tar):
   apptainer build umesh-analysis.sif docker-archive://umesh-analysis-docker.tar
   ```
2. Record a checksum and copy the single `umesh-analysis.sif` file onto the air-gapped host:
   ```bash
   sha256sum umesh-analysis.sif > umesh-analysis.sif.sha256
   ```

### Option C — Build `.sif` Locally from Source Definition

From the root of a cloned `umesh-analysis` repository:

```bash
# Unprivileged build (requires fakeroot support on the host):
apptainer build --fakeroot umesh-analysis.sif containers/apptainer.def

# Or with root privileges:
sudo apptainer build umesh-analysis.sif containers/apptainer.def
```

---

## 2. Verify the Container Image

Always pass `--cleanenv` (`-e`) on HPC systems so host environment modules (`LD_LIBRARY_PATH`, `PATH`, `PYTHONPATH`, etc.) do not interfere with the container's LLVM/Flang 23 runtime:

```bash
apptainer exec --cleanenv umesh-analysis.sif flang --version
apptainer exec --cleanenv umesh-analysis.sif fua-extract --help
apptainer exec --cleanenv umesh-analysis.sif fua-analyze --help
apptainer exec --cleanenv umesh-analysis.sif fua-opt --help
```

---

## 3. Analyze a Fortran Codebase End-to-End

Define host paths for your source code (mounted **read-only**) and output directory:

```bash
export SRC_DIR=/path/to/your/fortran_codebase
export OUT_DIR=/path/to/output_dir
export SIF=/path/to/umesh-analysis.sif
mkdir -p "$OUT_DIR"
```

> **Important:** Use the **exact same container bind path** (`/work/out`) for both Step 1 (`fua-extract`) and Step 2 (`fua-analyze`), because `project.fua.json` records the container-side paths to each `.hlfir.mlirbc` unit.

### Step 1 — Extract HLFIR (`fua-extract scan`)

`fua-extract scan` discovers Fortran sources, constructs the topological `MODULE`/`USE` DAG, skips Fortran `INCLUDE` fragments, auto-stubs unavailable external modules/includes (such as `mpi`, `mpi_f08`, `omp_lib`, `silo.inc`, or vendor libraries), and streams Flang 23 HLFIR directly to compact MLIR bytecode (`.hlfir.mlirbc`):

```bash
apptainer exec --cleanenv --containall \
  --bind "${SRC_DIR}:/work/src:ro,${OUT_DIR}:/work/out" \
  "$SIF" \
  fua-extract scan /work/src \
    --out-dir /work/out/extract \
    --project-name MyCode \
    -j 8
```

#### Common Extraction Flags for Real Codebases

| Situation | Flags to Append to `fua-extract scan` |
|---|---|
| Lowercase `.f90` files using `#include` / `#ifdef` | `--cpp` |
| Preprocessor macros | `-DMPI -DPRECISION=8` |
| Extra include search paths (use **container paths**) | `-I /work/src/include -I /work/src/shared` |
| Exclude tests / unrelated sub-programs | `--exclude Tests --exclude Tools` |
| Fixed-form Fortran 77 (`.f`, `.F`) | `--include-fixed` |
| Extra Flang frontend flags (e.g. default real-8) | `--flang-flag -fdefault-real-8` |
| Keep textual `.hlfir` instead of compact `.mlirbc` | `--no-bytecode` |
| Disable automatic legacy fixups (`LOGICAL ==`, `#error`, short `DATE_AND_TIME`, implicit `REAL`→`INT`) | `--strict-flang` |
| Print per-unit progress, timing, and output sizes | `-v` / `--verbose` |
| Print full `flang`/`fua-opt` commands, DAG levels, and retry trace | `--debug` |
| Set per-unit timeout / in-flight heartbeat interval (seconds) | `--timeout 300 --heartbeat 15` |
| Print `<ID>`-redacted Flang errors on terminal instead of local symbols | `--redact-stderr` |

> **Local Extraction Diagnostics & Legacy Resilience:**
> - Failed units print real Flang line numbers and symbol/type names locally and write full compiler stderr to `/work/out/extract/logs/<unit>.err.log` (strictly local; `report/redacted_diagnostics/` remains zero-leak audited).
> - `--lenient-retry` (enabled by default) automatically retries legacy `LOGICAL ==/.eq.` / `/=/.ne.`, unset `#error` directives, short `DATE_AND_TIME(VALUES=...)` calls, and implicit `REAL`→`INTEGER` conversions (`int(...)`) on temporary copies under `/work/out/extract/compat_src/` without modifying `/work/src`.
> - If a module still fails in a procedure body, `fua-extract` synthesizes an interface-preserving fallback `.mod` stub (retaining custom derived `TYPE`s, type-bound procedures such as `grad%init`/`grad%free`, generic interfaces, and body-stripped procedure signatures) so downstream units keep compiling.
> - If `warning: duplicate module definitions detected` appears, pass `--exclude <inactive_file.f90>` so the intended module provider is used.

Example with preprocessor flags and excludes (T-Flows style):

```bash
apptainer exec --cleanenv --containall \
  --bind "${SRC_DIR}:/work/src:ro,${OUT_DIR}:/work/out" \
  "$SIF" \
  fua-extract scan /work/src \
    --out-dir /work/out/extract \
    --project-name MyCode \
    --cpp \
    -DMPI \
    -I /work/src/Shared \
    --exclude Tests \
    -j 8
```

> **Note on `fua-extract wrap` vs. `scan` in containers:** `scan` is strongly preferred inside Apptainer/Singularity because the container intentionally omits host vendor compilers and MPI libraries, and `scan` auto-stubs external modules automatically. Use `wrap` only if your build system runs purely with tools available inside the container (and mount the build directory read-write).

### Step 2 — Whole-Program Analysis, UMesh Raising & Zero-Leak Diagnostics (`fua-analyze`)

```bash
apptainer exec --cleanenv --containall \
  --bind "${OUT_DIR}:/work/out" \
  "$SIF" \
  fua-analyze \
    --manifest /work/out/extract/project.fua.json \
    --out-dir /work/out/report \
    --emit-reports \
    --emit-op2map \
    --emit-umesh \
    --emit-llm-diagnostics \
    --verify-redaction
```

Optional flags:
- **Domain hints** (sharper set naming, halo/subset relationships, permutation/IO/non-mesh hints — see [`hints/bookleaf_hints.example.yaml`](../hints/bookleaf_hints.example.yaml)):
  bind the hints file and pass `--hints /work/hints.yaml`:
  ```bash
  apptainer exec --cleanenv --containall \
    --bind "${OUT_DIR}:/work/out,/path/to/mesh_hints.yaml:/work/hints.yaml:ro" \
    "$SIF" \
    fua-analyze \
      --manifest /work/out/extract/project.fua.json \
      --hints /work/hints.yaml \
      --out-dir /work/out/report \
      --emit-reports --emit-op2map --emit-umesh \
      --relax-permutation-maps \
      --emit-llm-diagnostics --verify-redaction
  ```
- **`--relax-permutation-maps`**: Also lowers single-permutation `op2_near_miss` loops (e.g. `iel = ielsort(ii)`) into `raised_loops.umesh.mlir`.
- **`--strict-console-io`**: By default, console `print`/`write(*, ...)`/`write(6, ...)`/`write(0, ...)` and internal string `write(buf, ...)` inside loops emit a non-blocking `W_CONSOLE_IO_IN_LOOP` warning while keeping the loop `op2_conformant` (file I/O and `read` remain `E_IO_IN_LOOP`). Pass `--strict-console-io` to treat console writes as hard `non_op2` errors.
- **`--max-reproducers N`**: Cap the number of anonymized `.anon.mlir` reproducers emitted (default: `15`).
- **`-v` / `--verbose`**: Print phase progress and timings to stderr during analysis.

### Step 3 (Optional) — Dynamic Runtime Profiling & Alias/Set Fusion (`fua-instrument`)

To discover which loops and paths actually execute for a specific run configuration — and which arrays, pointers, scratch slices, and loop sets are identical at runtime — use `fua-instrument` to create a **full staged copy** of your source tree with low-overhead loop-entry/exit and pointer/shape hooks, build it natively with your Cray/Intel (`ftn`/`ifx`/`ifort`) toolchain, run it, and fuse the resulting profile back into `fua-analyze`:

```bash
# 3a. Stage a FULL instrumented copy of the source tree (original SRC_DIR stays read-only)
export STAGED_DIR=/path/to/instrumented_src
mkdir -p "$STAGED_DIR"
apptainer exec --cleanenv --containall \
  --bind "${SRC_DIR}:/work/src:ro,${OUT_DIR}:/work/out,${STAGED_DIR}:/work/staged" \
  "$SIF" \
  fua-instrument \
    --src /work/src \
    --map /work/out/report/codebase_map.json \
    --out-dir /work/staged \
    --force

# 3b. On the host (not in the container), build the portable runtime library with the
#     compilers of your application. fua-instrument puts the script into STAGED_DIR:
FC=ftn CC=cc "${STAGED_DIR}/fua_rt/build_fua_rt.sh"
# (or FC=ifx CC=icx / FC=ifort CC=icc)

# 3c. Compile your application inside ${STAGED_DIR} with your normal build system, adding:
#   Fortran flag: -I${STAGED_DIR}/fua_rt
#   Link flag:    ${STAGED_DIR}/fua_rt/libfua_rt.a -lpthread
#   (and -Wl,--export-dynamic if you will use LD_PRELOAD)

# 3d. Run your configuration (zero runtime I/O; rank 0 dumps JSON on normal exit,
# Ctrl+C / SIGINT, Slurm SIGTERM, or live snapshot on SIGUSR1):
mkdir -p "${OUT_DIR}/runtime"
FUA_RT_OUT="${OUT_DIR}/runtime" srun ./your_app <args>
# Tip: interrupt early with Ctrl+C (SIGINT), scancel --signal=TERM <jobid>, or grab a
# live non-terminating snapshot with scancel --signal=USR1 <jobid> (or kill -USR1 <pid>).
# Optional: prepend LD_PRELOAD="${STAGED_DIR}/fua_rt/libfua_rt_preload.so" to track raw WORK/malloc pools.

# 3e. Fuse runtime execution counts, wall times, pointer aliases, set equivalences & map probes:
apptainer exec --cleanenv --containall \
  --bind "${OUT_DIR}:/work/out" \
  "$SIF" \
  fua-analyze \
    --manifest /work/out/extract/project.fua.json \
    --runtime-profile /work/out/runtime/fua_runtime_rank0.json \
    --out-dir /work/out/report_fused \
    --emit-reports \
    --emit-op2map \
    --emit-umesh \
    --exercised-only \
    --emit-llm-diagnostics \
    --verify-redaction
```

Runtime environment variables supported by `libfua_rt`:
- `FUA_RT_OUT=<dir_or_json>`: Where to write `fua_runtime_rank0.json` (default: current directory).
- `FUA_RT_ALL_RANKS=1`: Dump one JSON per MPI rank instead of rank 0 only (auto-detects `PALS_RANKID`, `PMI_RANK`, `SLURM_PROCID`, `OMPI_COMM_WORLD_RANK`).
- `FUA_RT_SAMPLE_MAPS=0`: Disable map and CSR probing.
- `FUA_RT_OWNERSHIP=1`, `FUA_RT_TRACE=1`: Ownership rehearsal and loop-result trace, see [CONVERSION.md](CONVERSION.md).
- `FUA_RT_NO_SIGNALS=1`: Disable automatic `SIGINT` (`Ctrl+C`), `SIGTERM`, and `SIGUSR1` signal handlers (by default, `libfua_rt` writes an atomic async-signal-safe JSON profile on `SIGINT`/`SIGTERM` before chaining to the previous handler, and writes a live snapshot without exiting on `SIGUSR1`).
- `FUA_RT_DISABLE=1`: Instant zero-overhead runtime kill-switch.

---

## 4. Inspecting Local Reports vs. Exporting Zero-Leak Diagnostics

After Step 2 completes on the host under `"$OUT_DIR/report"`:

| Path | Contains Proprietary Names? | Usage |
|---|---|---|
| `report/codebase_map.md` | **Yes — keep internal** | Human-readable summary, Mermaid topology graph, set/map/dat tables, scratch conflicts, near-miss/non-OP2 loops |
| `report/codebase_map.json` | **Yes — keep internal** | Full machine-readable catalog for downstream scripting |
| `report/mesh_graph.dot` | **Yes — keep internal** | Graphviz mesh connectivity graph (`dot -Tsvg mesh_graph.dot -o mesh.svg`) |
| `report/codebase.op2map.mlir` | **Yes — keep internal** | Verified `op2map` MLIR catalog |
| `report/raised_loops.umesh.mlir` | **Yes — keep internal** | `op2-mlir` `umesh`-dialect IR verifiable with `umesh-opt` |
| `report/codebase_aspects.md`, `.json` | **No (counts and fixed vocabulary only)** | What each loop needs before it can be converted, see [CONVERSION.md](CONVERSION.md) |
| `report/redacted_diagnostics/llm_diagnostics_bundle.md` | **No (zero-leak audited)** | Safe to copy out for LLM-assisted analyzer debugging |
| `report/redacted_diagnostics/reproducers/*.anon.mlir` | **No (zero-leak audited)** | Standalone anonymized HLFIR reproducers (unused OOP struct fields pruned) |

With `--verify-redaction`, `RedactionAuditor` scans every byte of `redacted_diagnostics/` against all proprietary identifiers, derived types/fields, file paths, and string literals, and **aborts with a non-zero exit code and deletes the bundle** if any token leaks.

You can re-verify any exported reproducer standalone inside the container:

```bash
apptainer exec --cleanenv --containall \
  --bind "${OUT_DIR}/report/redacted_diagnostics:/work/diag:ro" \
  "$SIF" \
  fua-opt --fua-loop-analysis /work/diag/reproducers/repro_001_*.anon.mlir
```

---

## 5. Slurm HPC Batch Script Template

For large codebases (50k–500k+ LOC), run extraction and analysis on a compute node:

```bash
#!/usr/bin/env bash
#SBATCH --job-name=umesh-analysis
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=8
#SBATCH --mem=32G
#SBATCH --time=00:30:00
#SBATCH --output=umesh-analysis-%j.log

set -euo pipefail
module load apptainer 2>/dev/null || module load singularity 2>/dev/null || true

CONTAINER_CMD="$(command -v apptainer || command -v singularity)"
SIF="/path/to/umesh-analysis.sif"
SRC_DIR="/path/to/proprietary_src"
OUT_DIR="${SCRATCH:-$PWD}/umesh_out_${SLURM_JOB_ID}"
mkdir -p "$OUT_DIR"

"$CONTAINER_CMD" exec --cleanenv --containall \
  --bind "${SRC_DIR}:/work/src:ro,${OUT_DIR}:/work/out" \
  "$SIF" \
  fua-extract scan /work/src \
    --out-dir /work/out/extract \
    --project-name ProprietaryApp \
    --cpp \
    -j "${SLURM_CPUS_PER_TASK:-8}"

"$CONTAINER_CMD" exec --cleanenv --containall \
  --bind "${OUT_DIR}:/work/out" \
  "$SIF" \
  fua-analyze \
    --manifest /work/out/extract/project.fua.json \
    --out-dir /work/out/report \
    --emit-reports \
    --emit-op2map \
    --emit-umesh \
    --emit-llm-diagnostics \
    --verify-redaction

echo "Local map:      ${OUT_DIR}/report/codebase_map.md"
echo "Safe to export: ${OUT_DIR}/report/redacted_diagnostics/"
```

---

## 6. Troubleshooting

- **`libLLVM` / `libstdc++` / Python mismatch errors on HPC:** Always include `--cleanenv` (`-e`). Without it, host environment modules leak `LD_LIBRARY_PATH` and `PYTHONPATH` into the container.
- **`No such file or directory` when `fua-analyze` opens `.hlfir.mlirbc` files:** Ensure `--bind "${OUT_DIR}:/work/out"` uses the **same container target path** (`/work/out`) in both `fua-extract` and `fua-analyze`.
- **`no space left on device` during `apptainer pull`:** Set `APPTAINER_CACHEDIR` and `APPTAINER_TMPDIR` (or `SINGULARITY_CACHEDIR` / `SINGULARITY_TMPDIR`) to a scratch filesystem before pulling.
- **Older Singularity 3.x flags:** `--cleanenv` (`-e`), `--containall` (`-C`), and `--bind` (`-B`) are supported across Singularity 3.x and Apptainer 1.x.
- **Read-only `/tmp` with `--containall`:** If your cluster restricts container temp space under `--containall`, add `--workdir "${SCRATCH:-/tmp}/fua_work"` (or bind a scratch `/tmp` via `--bind "${SCRATCH}/tmp:/tmp"`).
- **Pulling from a private registry mirror:** Set `APPTAINER_DOCKER_USERNAME` and `APPTAINER_DOCKER_PASSWORD` (or `apptainer registry login`) before running `apptainer pull`.
