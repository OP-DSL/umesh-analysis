#!/usr/bin/env bash
# Fast binary dependency installation for Ubuntu 22.04/24.04 and Debian 12/13
# using official prebuilt LLVM/MLIR/Clang/Flang packages from apt.llvm.org.
#
# Usage:
#   sudo ./scripts/install-deps-ubuntu.sh [--llvm-major 23]
#   ./scripts/install-deps-ubuntu.sh [--llvm-major 23]   # uses sudo automatically if non-root

set -euo pipefail

LLVM_MAJOR="${LLVM_MAJOR:-23}"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --llvm-major)
      LLVM_MAJOR="$2"
      shift 2
      ;;
    -h|--help)
      sed -n '2,8p' "$0"
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

SUDO=()
if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
  SUDO=(sudo)
fi

if [[ ! -f /etc/os-release ]]; then
  echo "error: /etc/os-release not found; this script supports Ubuntu/Debian only." >&2
  exit 1
fi
# shellcheck source=/dev/null
source /etc/os-release

CODENAME="${VERSION_CODENAME:-}"
if [[ -z "$CODENAME" ]]; then
  CODENAME="$(lsb_release -cs 2>/dev/null || true)"
fi
if [[ -z "$CODENAME" ]]; then
  echo "error: could not determine Debian/Ubuntu distribution codename." >&2
  exit 1
fi

echo "==> Installing base build tools and LLVM/MLIR/Flang ${LLVM_MAJOR} dev dependencies (${ID} ${CODENAME})..."
export DEBIAN_FRONTEND=noninteractive

"${SUDO[@]}" apt-get update
"${SUDO[@]}" apt-get install -y --no-install-recommends \
  ca-certificates \
  curl \
  gnupg \
  git \
  cmake \
  ninja-build \
  python3 \
  build-essential \
  zlib1g-dev \
  libzstd-dev \
  libxml2-dev \
  libedit-dev \
  libffi-dev \
  libncurses-dev

echo "==> Configuring apt.llvm.org repository for LLVM ${LLVM_MAJOR} (${CODENAME})..."
"${SUDO[@]}" install -d -m 0755 /etc/apt/keyrings
curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key \
  | "${SUDO[@]}" gpg --dearmor --yes -o /etc/apt/keyrings/apt.llvm.org.gpg

REPO_LINE="deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] https://apt.llvm.org/${CODENAME}/ llvm-toolchain-${CODENAME}-${LLVM_MAJOR} main"
echo "$REPO_LINE" | "${SUDO[@]}" tee "/etc/apt/sources.list.d/llvm-${LLVM_MAJOR}.list" >/dev/null

"${SUDO[@]}" apt-get update
"${SUDO[@]}" apt-get install -y --no-install-recommends \
  "llvm-${LLVM_MAJOR}" \
  "llvm-${LLVM_MAJOR}-dev" \
  "llvm-${LLVM_MAJOR}-tools" \
  "libmlir-${LLVM_MAJOR}-dev" \
  "mlir-${LLVM_MAJOR}-tools" \
  "clang-${LLVM_MAJOR}" \
  "libclang-${LLVM_MAJOR}-dev" \
  "flang-${LLVM_MAJOR}" \
  "libflang-${LLVM_MAJOR}-dev" \
  "lld-${LLVM_MAJOR}"

LLVM_PREFIX="/usr/lib/llvm-${LLVM_MAJOR}"
echo "==> Verifying installed toolchain at ${LLVM_PREFIX}..."
"${LLVM_PREFIX}/bin/flang" --version
ISO_MOD="$("${LLVM_PREFIX}/bin/flang" -print-file-name=iso_c_binding.mod)"
if [[ ! -f "$ISO_MOD" ]]; then
  echo "warning: iso_c_binding.mod was not found at '${ISO_MOD}'." >&2
else
  echo "    Found intrinsic module: ${ISO_MOD}"
fi

cat <<EOF

==> Done! Configure and build umesh-analysis with:
  cmake -S . -B build -G Ninja \\
    -DCMAKE_BUILD_TYPE=Release \\
    -DCMAKE_C_COMPILER=${LLVM_PREFIX}/bin/clang \\
    -DCMAKE_CXX_COMPILER=${LLVM_PREFIX}/bin/clang++ \\
    -DFUA_LLVM_PREFIX=${LLVM_PREFIX}
  cmake --build build -j
  ctest --test-dir build --output-on-failure
EOF
