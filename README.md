# `umesh-analysis` (`fortran-umesh-analyzer`)

[![CI](https://github.com/OP-DSL/umesh-analysis/actions/workflows/ci.yml/badge.svg)](https://github.com/OP-DSL/umesh-analysis/actions/workflows/ci.yml)
[![Container](https://github.com/OP-DSL/umesh-analysis/actions/workflows/container.yml/badge.svg)](https://github.com/OP-DSL/umesh-analysis/actions/workflows/container.yml)

Whole-program static analyzer and MLIR dialect suite for mapping large Fortran 90/95/2003 unstructured-mesh codebases to the **OP2 DSL** and raising conformant loops to **`op2-mlir`'s `umesh` dialect** — with **zero-leak anonymized diagnostics** designed for air-gapped / proprietary codebases.

---

## Quick Start (No Pre-Installed LLVM Required)

Pick the setup workflow for your environment (see [docs/INSTALL.md](docs/INSTALL.md) for all dependency workflows and [docs/APPTAINER.md](docs/APPTAINER.md) for the complete Apptainer / Singularity HPC & air-gapped guide):

| Environment | Recommended Workflow | Time |
|---|---|---|
| **Any Linux / HPC with Docker, Podman, or Apptainer** | `docker pull ghcr.io/op-dsl/umesh-analysis:latest` or `apptainer pull umesh-analysis.sif docker://ghcr.io/op-dsl/umesh-analysis:latest` | ~30 s |
| **Ubuntu 22.04/24.04 or Debian 12/13** | `./scripts/install-deps-ubuntu.sh && cmake --preset ubuntu-apt-llvm23 && cmake --build --preset ubuntu-apt-llvm23 -j` | ~2 min |
| **RHEL / Rocky / Alma / Fedora / SUSE / macOS** | `./scripts/install-system-deps.sh && ./scripts/install-llvm-flang.sh && cmake --preset local-llvm && cmake --build --preset local-llvm -j` | ~30 min |
| **Non-root HPC node** | `mamba env create -f environment.yml && conda activate umesh-analysis && ./scripts/install-llvm-flang.sh` | ~30 min |
| **Air-gapped / offline network** | Run `./scripts/prepare-offline-bundle.sh` (or `apptainer pull`) on a connected host and transfer the bundle | offline |
| **Pre-installed LLVM/MLIR/Flang 23** | `cmake -S . -B build -G Ninja -DFUA_LLVM_PREFIX=/path/to/llvm-flang && cmake --build build -j` | ~20 s |

Verify your build with:
```bash
ctest --test-dir build --output-on-failure
```

---

## Architecture & Components

- **`fua-extract` ([`tools/fua-extract/`](tools/fua-extract/))** — Resilient Flang 23 HLFIR extraction driver (pure Python 3 stdlib).
  - **`scan` mode**: Zero-config topological `MODULE`/`USE` DAG builder with automatic stub `.mod`/`.inc` generation for unavailable external libraries (`mpi`, `omp_lib`, `silo.inc`, and arbitrary vendor modules).
  - **`wrap` mode**: Drop-in Fortran compiler wrapper (`FC=...`) for existing Make/CMake build systems with custom macros or generated headers.
  - Gracefully isolates per-file parse/semantic failures into `project.fua.json` so analysis continues over all valid translation units.
- **`op2map` MLIR Dialect ([`include/FUA/Dialect/OP2Map/`](include/FUA/Dialect/OP2Map/))** — Complementary discovery and conformance dialect modeling discovered sets (with halo/subset hierarchies & dynamic flags), mappings (`fixed_arity`, `permutation`, `csr_variable_arity`, `linked_list`), per-set dats (with handle aliases & scratch-set conflicts), classified loops (`op2_conformant`, `op2_near_miss`, `non_op2`, `underdefined`, `non_mesh`), and off-loop set-data accesses.
- **`fua-analyze` ([`tools/fua-analyze/`](tools/fua-analyze/))** — Whole-program interprocedural HLFIR analyzer:
  - Intraprocedural `fir.do_loop`, whole-array (`hlfir.elemental`/`hlfir.assign`), and CFG back-edge loop analysis (indirection depth 0/1/2+, fixed vs. CSR/linked-list arity, read/write/rw/inc/min/max/argmin/argmax, loop-carried deps, dynamic alloc/IO/MPI/early-exit blockers).
  - Whole-program storage identity & automatic `C_LOC`/`C_F_POINTER` pointer/handle-table alias recovery.
  - Bottom-up SCC callee summarization (hidden indirect reads inside helpers, transitive side effects) and top-down call-context specialization (polymorphic kernels invoked on multiple sets).
  - Global mesh topology discovery, off-loop set-data access auditing, verified `op2map` MLIR emission, `op2-mlir` `umesh` raising, human/machine reports, and zero-leak anonymized diagnostic export.
- **`fua-opt` ([`tools/fua-opt/`](tools/fua-opt/))** — MLIR opt/pass runner (`--fua-loop-analysis`, `--fua-anonymize`) for verifying `op2map` IR and re-running anonymized reproducers standalone.

---

## Analyzing a Fortran Codebase

### 1. Extract HLFIR (`fua-extract`)

Zero-config directory scan:
```bash
./tools/fua-extract/fua-extract scan /path/to/fortran_codebase \
  --out-dir /path/to/extract_out \
  --project-name MyApp \
  -DOPTIONAL_MACRO
```

Or wrap an existing Make/CMake build:
```bash
./tools/fua-extract/fua-extract wrap \
  --out-dir /path/to/extract_out \
  --project-name MyApp \
  make -j4
```

### 2. Analyze, Raise, and Export Diagnostics (`fua-analyze`)

Works with **zero hints** out of the box; optionally pass `--hints mesh_hints.yaml` (see [`hints/bookleaf_hints.example.yaml`](hints/bookleaf_hints.example.yaml)) and `--relax-permutation-maps` to also raise single-permutation `op2_near_miss` loops:

```bash
./build/bin/fua-analyze \
  --manifest /path/to/extract_out/project.fua.json \
  --out-dir /path/to/report_out \
  --emit-reports \
  --emit-op2map \
  --emit-umesh \
  --emit-llm-diagnostics \
  --verify-redaction
```

### 3. Local Outputs vs. Safe-to-Export Diagnostics

**Local only (contains your codebase identifiers — keep internal):**
- `codebase_map.json` — full machine-readable topology, loops, accesses, issues, off-loop accesses, and isolated frontend failures
- `codebase_map.md` — executive summary, Mermaid topology diagram, set/map tables, scratch conflicts, near-miss/non-OP2 loops
- `mesh_graph.dot` — Graphviz set/mapping topology graph
- `codebase.op2map.mlir` — verified `op2map` MLIR catalog
- `raised_loops.umesh.mlir` — `op2-mlir` `umesh`-dialect IR verifiable directly with `umesh-opt`

**Safe to copy out to an LLM (strictly zero-leak audited):**
- `redacted_diagnostics/llm_diagnostics_bundle.md` — telemetry, diagnostic histogram, sanitized Flang error templates, and reproducer index
- `redacted_diagnostics/reproducers/*.anon.mlir` — minimal, MLIR-verified, standalone anonymized HLFIR reproducers

With `--verify-redaction`, `RedactionAuditor` scans every emitted byte against all collected proprietary symbol, derived-type, field, path, and string tokens and **withholds the bundle with a non-zero exit code** if any leak is detected. Any reproducer can be re-analyzed standalone without access to the proprietary codebase:

```bash
./build/bin/fua-opt --fua-loop-analysis redacted_diagnostics/reproducers/repro_001_*.anon.mlir
```

---

### 4. Assessing a conversion

[docs/CONVERSION.md](docs/CONVERSION.md) describes the run-time profile, the names-free `codebase_aspects.md`, the CSR-to-edge-loop analysis, the data-ownership rehearsal and the loop-by-loop comparison of two builds.

---

## GitHub Actions Workflows

- [`.github/workflows/ci.yml`](.github/workflows/ci.yml) — Builds and tests on `ubuntu-24.04` using prebuilt `apt.llvm.org` LLVM/MLIR/Flang 23 packages (runs all Lit, interprocedural, and real-Flang Fortran E2E smoke tests + shellcheck/Python lint).
- [`.github/workflows/container.yml`](.github/workflows/container.yml) — Builds, smoke-tests, and publishes `ghcr.io/op-dsl/umesh-analysis` runtime images (usable with Docker, Podman, or Apptainer).
- [`.github/workflows/build-llvm-from-source.yml`](.github/workflows/build-llvm-from-source.yml) — On-demand workflow (`workflow_dispatch`) to verify `scripts/install-llvm-flang.sh` from upstream LLVM source and optionally publish a prebuilt toolchain tarball artifact.
