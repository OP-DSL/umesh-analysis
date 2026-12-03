# Installation & Dependency Workflows

`umesh-analysis` (`fua-extract`, `fua-analyze`, `fua-opt`) requires:
- **LLVM + MLIR + Clang + Flang 23.x** (specifically `flang` + intrinsic `.mod` files at extraction time, and `LLVMConfig.cmake` / `MLIRConfig.cmake` / `ClangConfig.cmake` / `FlangConfig.cmake` with `FIRDialect`/`HLFIRDialect` at build time)
- **C++20 compiler** (GCC 11+ or Clang 16+), **CMake >= 3.20**, **Ninja**
- **Python >= 3.9** (standard library only — zero third-party `pip` packages required)

Choose the workflow below that best matches your system.

---

## Workflow 1: Prebuilt Container (Zero LLVM Install — Fastest)

Ideal for workstations, CI runners, and **HPC / air-gapped clusters** with Docker, Podman, or Apptainer/Singularity.

### Docker / Podman
```bash
docker pull ghcr.io/op-dsl/umesh-analysis:latest

docker run --rm \
  -v /path/to/fortran_src:/work/src:ro \
  -v /path/to/output:/work/out \
  ghcr.io/op-dsl/umesh-analysis:latest bash -c '
    fua-extract scan /work/src --out-dir /work/out/extract --project-name MyApp &&
    fua-analyze --manifest /work/out/extract/project.fua.json \
      --out-dir /work/out/report --emit-reports --emit-op2map \
      --emit-umesh --emit-llm-diagnostics --verify-redaction
  '
```

### Apptainer / Singularity (HPC Clusters — No Root Required)

For the full Apptainer/Singularity guide — including `--cleanenv`/`--containall` isolation, preprocessor/exclude flags, air-gapped `.sif` transfer, Slurm batch scripts, and HPC troubleshooting — see **[docs/APPTAINER.md](APPTAINER.md)**.

```bash
# Pull once on a login node or build host (creates a single portable .sif file):
apptainer pull umesh-analysis.sif docker://ghcr.io/op-dsl/umesh-analysis:latest

# Copy umesh-analysis.sif onto any air-gapped cluster and run read-only:
apptainer exec --cleanenv --containall \
  --bind /path/to/fortran_src:/work/src:ro,/path/to/output:/work/out \
  umesh-analysis.sif \
  fua-extract scan /work/src --out-dir /work/out/extract --project-name MyApp

apptainer exec --cleanenv --containall \
  --bind /path/to/output:/work/out \
  umesh-analysis.sif \
  fua-analyze --manifest /work/out/extract/project.fua.json \
    --out-dir /work/out/report --emit-reports --emit-op2map \
    --emit-umesh --emit-llm-diagnostics --verify-redaction
```

To build the container locally instead of pulling from GHCR:
```bash
docker build -t umesh-analysis:latest .
# or for Apptainer:
apptainer build --fakeroot umesh-analysis.sif containers/apptainer.def
```

---

## Workflow 2: Ubuntu 22.04/24.04 & Debian 12/13 (Prebuilt `apt.llvm.org` Packages — ~1 min)

No LLVM compilation required. Installs official LLVM/MLIR/Clang/Flang 23 binaries and dev libraries directly from `apt.llvm.org`:

```bash
./scripts/install-deps-ubuntu.sh --llvm-major 23

cmake --preset ubuntu-apt-llvm23
cmake --build --preset ubuntu-apt-llvm23 -j
ctest --preset ubuntu-apt-llvm23
```

Optional system-wide or local prefix install:
```bash
cmake --install build --prefix /opt/umesh-analysis
```

---

## Workflow 3: RHEL / Rocky / AlmaLinux / Fedora / openSUSE / macOS (Minimal Source Bootstrap)

On systems without prebuilt LLVM/Flang 23 packages, `scripts/install-llvm-flang.sh` builds only the minimal required subset (`mlir;clang;flang` targeting `Native` only, with tests/examples/GPU backends disabled to save time and disk space).

### Step 1 — Install host build tools
```bash
./scripts/install-system-deps.sh
```
On RHEL/Rocky/AlmaLinux 8 or 9, enable `gcc-toolset-13` for C++20 support:
```bash
source /opt/rh/gcc-toolset-13/enable
```

### Step 2 — Build & install minimal LLVM + MLIR + Flang 23
```bash
./scripts/install-llvm-flang.sh \
  --llvm-tag llvmorg-23.1.6 \
  --prefix "${PWD}/third_party/llvm-install" \
  --clean-build
```
Notes:
- `--link-jobs` defaults to auto-scaling based on available RAM (~6 GB per link job, capped at 4) to prevent OOM during Flang/MLIR linking.
- Pass `--jobs N` / `--link-jobs 1` on memory-constrained machines (< 16 GB RAM).
- `lld` and `ccache` are enabled automatically if installed.

### Step 3 — Configure, build, and test `umesh-analysis`
```bash
source third_party/llvm-install/fua-env.sh
cmake --preset local-llvm
cmake --build --preset local-llvm -j
ctest --preset local-llvm
```

---

## Workflow 4: Non-Root HPC Login Nodes (Conda / Mamba + Source Bootstrap)

If you do not have `sudo` and the system compiler/CMake/Ninja are too old (e.g., CentOS 7 / older SLES / locked-down RHEL):

```bash
mamba env create -f environment.yml   # or: conda env create -f environment.yml
conda activate umesh-analysis

./scripts/install-llvm-flang.sh \
  --prefix "$CONDA_PREFIX/llvm-flang" \
  --clean-build

source "$CONDA_PREFIX/llvm-flang/fua-env.sh"
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DFUA_LLVM_PREFIX="$CONDA_PREFIX/llvm-flang"
cmake --build build -j
ctest --test-dir build --output-on-failure
```

---

## Workflow 5: Air-Gapped / Offline Proprietary Environments

Two options for environments with zero internet access:

### Option A — Single-File Container Image (Recommended)
On an internet-connected machine:
```bash
apptainer pull umesh-analysis.sif docker://ghcr.io/op-dsl/umesh-analysis:latest
# or export Docker image:
docker pull ghcr.io/op-dsl/umesh-analysis:latest
docker save ghcr.io/op-dsl/umesh-analysis:latest | gzip > umesh-analysis-image.tar.gz
```
Transfer `umesh-analysis.sif` (or `umesh-analysis-image.tar.gz`) to the air-gapped system and run as in Workflow 1.

### Option B — Offline Source Tarball Bundle
On an internet-connected machine:
```bash
./scripts/prepare-offline-bundle.sh --out /tmp/umesh-offline-bundle --llvm-tag llvmorg-23.1.6
```
Transfer `/tmp/umesh-offline-bundle` to the air-gapped machine (which only needs a C++20 compiler, CMake >= 3.20, Ninja, and Python 3), then run:
```bash
/path/to/umesh-offline-bundle/BUILD_OFFLINE.sh /path/to/work_dir
```

---

## Workflow 6: Existing LLVM/MLIR/Flang Installation (e.g., Shared with `op2-mlir`)

If you already have an LLVM/MLIR/Clang/Flang 23 installation (such as the one built for [`OP-DSL/op2-mlir`](https://github.com/OP-DSL/op2-mlir)), simply point CMake to its prefix (or set `FUA_LLVM_PREFIX` / `FLANG_INSTALL_PATH`):

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DFUA_LLVM_PREFIX=/path/to/llvm-23-flang-install
cmake --build build -j
ctest --test-dir build --output-on-failure
```

If LLVM and Flang were installed into **separate** prefixes, pass their CMake directories individually:
```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_DIR=/path/to/llvm/lib/cmake/llvm \
  -DMLIR_DIR=/path/to/llvm/lib/cmake/mlir \
  -DClang_DIR=/path/to/llvm/lib/cmake/clang \
  -DFlang_DIR=/path/to/flang/lib/cmake/flang
```
