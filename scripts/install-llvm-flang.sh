#!/usr/bin/env bash
# Build and install the minimal LLVM + MLIR + Clang + Flang toolchain required
# by umesh-analysis on any Linux/macOS system without prebuilt LLVM packages.
# Also supports fully offline / air-gapped builds via --src-dir.
#
# Usage:
#   ./scripts/install-llvm-flang.sh [options]
#
# Options:
#   --llvm-tag TAG       LLVM git tag to fetch (default: llvmorg-23.1.6)
#   --src-dir DIR        Use an existing local/offline llvm-project checkout or
#                        extracted source tarball (skips git clone/download)
#   --prefix DIR         Install prefix (default: <repo>/third_party/llvm-install)
#   --build-dir DIR      Build directory (default: <repo>/third_party/llvm-build)
#   --jobs N             Parallel compile jobs (default: nproc)
#   --link-jobs N        Parallel link jobs (default: auto-scaled by RAM, max 4)
#   --cc PATH            C compiler (default: $CC or auto-detected)
#   --cxx PATH           C++ compiler (default: $CXX or auto-detected)
#   --use-lld            Use lld linker if available (default: auto)
#   --no-lld             Do not force lld linker
#   --assertions         Enable LLVM assertions (default: OFF for smaller/faster build)
#   --clean-build        Remove build directory after successful install
#   -h, --help           Show this help

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

LLVM_TAG="${LLVM_TAG:-llvmorg-23.1.6}"
SRC_DIR=""
PREFIX="${REPO_ROOT}/third_party/llvm-install"
BUILD_DIR="${REPO_ROOT}/third_party/llvm-build"
JOBS=""
LINK_JOBS=""
CC_BIN="${CC:-}"
CXX_BIN="${CXX:-}"
USE_LLD="auto"
ASSERTIONS="OFF"
CLEAN_BUILD=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --llvm-tag) LLVM_TAG="$2"; shift 2 ;;
    --src-dir) SRC_DIR="$2"; shift 2 ;;
    --prefix) PREFIX="$2"; shift 2 ;;
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    --jobs|-j) JOBS="$2"; shift 2 ;;
    --link-jobs) LINK_JOBS="$2"; shift 2 ;;
    --cc) CC_BIN="$2"; shift 2 ;;
    --cxx) CXX_BIN="$2"; shift 2 ;;
    --use-lld) USE_LLD="on"; shift ;;
    --no-lld) USE_LLD="off"; shift ;;
    --assertions) ASSERTIONS="ON"; shift ;;
    --clean-build) CLEAN_BUILD=1; shift ;;
    -h|--help)
      sed -n '2,23p' "$0"
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

# Detect CPU count
if [[ -z "$JOBS" ]]; then
  if command -v nproc >/dev/null 2>&1; then
    JOBS="$(nproc)"
  elif command -v sysctl >/dev/null 2>&1; then
    JOBS="$(sysctl -n hw.ncpu)"
  else
    JOBS=4
  fi
fi

# Auto-scale parallel link jobs to avoid OOM (~4-6 GB RAM per Flang/MLIR link)
if [[ -z "$LINK_JOBS" ]]; then
  LINK_JOBS=2
  if [[ -r /proc/meminfo ]]; then
    MEM_KB="$(awk '/MemTotal:/ {print $2}' /proc/meminfo)"
    MEM_GB="$((MEM_KB / 1024 / 1024))"
    EST="$((MEM_GB / 6))"
    if (( EST < 1 )); then EST=1; fi
    if (( EST > 4 )); then EST=4; fi
    LINK_JOBS="$EST"
  fi
fi

# Verify required host tools
for tool in cmake ninja python3; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "error: required build tool '$tool' not found on PATH." >&2
    echo "Run ./scripts/install-system-deps.sh or activate conda environment.yml first." >&2
    exit 1
  fi
done

# Auto-enable RHEL/Rocky gcc-toolset-13 if default g++ is too old (< 11)
if [[ -z "$CC_BIN" && -z "$CXX_BIN" ]]; then
  if [[ -x /opt/rh/gcc-toolset-13/root/usr/bin/g++ ]]; then
    SYS_GXX_VER="$(g++ -dumpversion 2>/dev/null | cut -d. -f1 || echo 0)"
    if (( SYS_GXX_VER < 11 )); then
      echo "==> System g++ (${SYS_GXX_VER}) < 11; using /opt/rh/gcc-toolset-13."
      CC_BIN="/opt/rh/gcc-toolset-13/root/usr/bin/gcc"
      CXX_BIN="/opt/rh/gcc-toolset-13/root/usr/bin/g++"
    fi
  fi
fi

# Fetch llvm-project source if --src-dir not supplied
if [[ -z "$SRC_DIR" ]]; then
  SRC_DIR="${REPO_ROOT}/third_party/llvm-project-${LLVM_TAG}"
  if [[ ! -d "${SRC_DIR}/llvm" ]]; then
    mkdir -p "$(dirname "$SRC_DIR")"
    echo "==> Fetching llvm-project (${LLVM_TAG}) into ${SRC_DIR}..."
    if command -v git >/dev/null 2>&1; then
      git clone --depth 1 --branch "${LLVM_TAG}" \
        https://github.com/llvm/llvm-project.git "${SRC_DIR}"
    else
      TAR_URL="https://github.com/llvm/llvm-project/archive/refs/tags/${LLVM_TAG}.tar.gz"
      mkdir -p "${SRC_DIR}"
      curl -fsSL "${TAR_URL}" | tar -xz --strip-components=1 -C "${SRC_DIR}"
    fi
  else
    echo "==> Reusing existing llvm-project source at ${SRC_DIR}"
  fi
else
  if [[ ! -d "${SRC_DIR}/llvm" ]]; then
    echo "error: --src-dir '${SRC_DIR}' does not contain an 'llvm/' subdirectory." >&2
    exit 1
  fi
fi

CMAKE_ARGS=(
  -S "${SRC_DIR}/llvm"
  -B "${BUILD_DIR}"
  -G Ninja
  -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_INSTALL_PREFIX="${PREFIX}"
  -DLLVM_ENABLE_PROJECTS="mlir;clang;flang"
  -DLLVM_TARGETS_TO_BUILD="Native"
  -DLLVM_INSTALL_UTILS=ON
  -DLLVM_ENABLE_ASSERTIONS="${ASSERTIONS}"
  -DLLVM_OPTIMIZED_TABLEGEN=ON
  -DLLVM_PARALLEL_LINK_JOBS="${LINK_JOBS}"
  -DLLVM_BUILD_EXAMPLES=OFF
  -DLLVM_INCLUDE_EXAMPLES=OFF
  -DLLVM_INCLUDE_TESTS=OFF
  -DLLVM_INCLUDE_BENCHMARKS=OFF
  -DMLIR_INCLUDE_TESTS=OFF
  -DCLANG_INCLUDE_TESTS=OFF
  -DFLANG_INCLUDE_TESTS=OFF
  -DCLANG_ENABLE_ARCMT=OFF
  -DCLANG_ENABLE_STATIC_ANALYZER=OFF
)

if [[ -n "$CC_BIN" ]]; then
  CMAKE_ARGS+=(-DCMAKE_C_COMPILER="${CC_BIN}")
fi
if [[ -n "$CXX_BIN" ]]; then
  CMAKE_ARGS+=(-DCMAKE_CXX_COMPILER="${CXX_BIN}")
fi

if [[ "$USE_LLD" == "on" ]]; then
  CMAKE_ARGS+=(-DLLVM_USE_LINKER=lld)
elif [[ "$USE_LLD" == "auto" ]]; then
  if command -v ld.lld >/dev/null 2>&1 || command -v lld >/dev/null 2>&1; then
    CMAKE_ARGS+=(-DLLVM_USE_LINKER=lld)
  fi
fi

if command -v ccache >/dev/null 2>&1; then
  CMAKE_ARGS+=(-DLLVM_CCACHE_BUILD=ON)
fi

echo "==> Configuring minimal LLVM + MLIR + Clang + Flang build..."
echo "    Source:     ${SRC_DIR}"
echo "    Build dir:  ${BUILD_DIR}"
echo "    Prefix:     ${PREFIX}"
echo "    Jobs:       ${JOBS} (link jobs: ${LINK_JOBS})"
cmake "${CMAKE_ARGS[@]}"

echo "==> Building LLVM + MLIR + Clang + Flang (this may take 20-60 min depending on cores)..."
cmake --build "${BUILD_DIR}" --parallel "${JOBS}"

echo "==> Installing to ${PREFIX}..."
cmake --install "${BUILD_DIR}"

echo "==> Verifying installed Flang and intrinsic modules..."
"${PREFIX}/bin/flang" --version
ISO_MOD="$("${PREFIX}/bin/flang" -print-file-name=iso_c_binding.mod)"
if [[ ! -f "$ISO_MOD" ]]; then
  echo "error: expected Flang intrinsic module iso_c_binding.mod not found (got '${ISO_MOD}')." >&2
  exit 1
fi
echo "    Found intrinsic module: ${ISO_MOD}"

# Emit convenience environment script
cat > "${PREFIX}/fua-env.sh" <<EOF
# Source this file to put the locally built LLVM/MLIR/Flang toolchain on PATH:
#   source "${PREFIX}/fua-env.sh"
export FUA_LLVM_PREFIX="${PREFIX}"
export LLVM_INSTALL_PATH="${PREFIX}"
export FLANG_INSTALL_PATH="${PREFIX}"
export LLVM_DIR="${PREFIX}/lib/cmake/llvm"
export MLIR_DIR="${PREFIX}/lib/cmake/mlir"
export Clang_DIR="${PREFIX}/lib/cmake/clang"
export Flang_DIR="${PREFIX}/lib/cmake/flang"
export PATH="${PREFIX}/bin:\$PATH"
EOF

if [[ "$CLEAN_BUILD" -eq 1 ]]; then
  echo "==> Cleaning temporary build directory ${BUILD_DIR}..."
  rm -rf "${BUILD_DIR}"
fi

cat <<EOF

==> Minimal LLVM/MLIR/Flang toolchain installed successfully!
    Activate environment:
      source "${PREFIX}/fua-env.sh"

    Build umesh-analysis:
      cmake -S "${REPO_ROOT}" -B "${REPO_ROOT}/build" -G Ninja \\
        -DCMAKE_BUILD_TYPE=Release \\
        -DFUA_LLVM_PREFIX="${PREFIX}"
      cmake --build "${REPO_ROOT}/build" -j "${JOBS}"
      ctest --test-dir "${REPO_ROOT}/build" --output-on-failure
EOF
