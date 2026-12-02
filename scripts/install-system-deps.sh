#!/usr/bin/env bash
# Install OS-level build prerequisites (C++20 compiler, CMake, Ninja, Python 3,
# git, lld) on systems where LLVM/MLIR/Flang will be built from source via
# scripts/install-llvm-flang.sh.
#
# Supports: Ubuntu/Debian (apt), RHEL/Rocky/AlmaLinux/Fedora (dnf),
# openSUSE (zypper), and macOS (Homebrew).
#
# Usage:
#   ./scripts/install-system-deps.sh

set -euo pipefail

OS="$(uname -s)"

if [[ "$OS" == "Darwin" ]]; then
  if ! command -v brew >/dev/null 2>&1; then
    echo "error: Homebrew is required on macOS (https://brew.sh)." >&2
    exit 1
  fi
  echo "==> Installing macOS build prerequisites via Homebrew..."
  brew install cmake ninja python@3.12 git ccache
  echo "==> Done! Next run: ./scripts/install-llvm-flang.sh"
  exit 0
fi

SUDO=()
if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
  SUDO=(sudo)
fi

if [[ ! -f /etc/os-release ]]; then
  echo "error: cannot detect Linux distribution (/etc/os-release missing)." >&2
  exit 1
fi
# shellcheck source=/dev/null
source /etc/os-release

case "${ID}" in
  ubuntu|debian)
    echo "==> Installing prerequisites via apt (${ID} ${VERSION_ID:-})..."
    export DEBIAN_FRONTEND=noninteractive
    "${SUDO[@]}" apt-get update
    "${SUDO[@]}" apt-get install -y --no-install-recommends \
      build-essential cmake ninja-build python3 git curl ca-certificates \
      lld zlib1g-dev libzstd-dev libxml2-dev
    echo "==> Note: On Ubuntu 22.04/24.04 or Debian 12/13, you can skip building LLVM"
    echo "    from source by running: ./scripts/install-deps-ubuntu.sh"
    ;;
  rhel|rocky|almalinux|centos|ol)
    echo "==> Installing prerequisites via dnf (${ID} ${VERSION_ID:-})..."
    "${SUDO[@]}" dnf install -y \
      cmake ninja-build python3 git curl which diffutils \
      zlib-devel libxml2-devel libzstd-devel
    MAJOR="${VERSION_ID%%.*}"
    if [[ "$MAJOR" == "8" || "$MAJOR" == "9" ]]; then
      echo "==> Installing gcc-toolset-13 for C++20 support on EL${MAJOR}..."
      "${SUDO[@]}" dnf install -y gcc-toolset-13 gcc-toolset-13-gcc-c++ gcc-toolset-13-binutils || \
        "${SUDO[@]}" dnf install -y gcc gcc-c++
      echo "==> Enable GCC 13 before building LLVM:"
      echo "    source /opt/rh/gcc-toolset-13/enable"
    else
      "${SUDO[@]}" dnf install -y gcc gcc-c++ lld
    fi
    ;;
  fedora)
    echo "==> Installing prerequisites via dnf (Fedora)..."
    "${SUDO[@]}" dnf install -y \
      gcc gcc-c++ clang lld cmake ninja-build python3 git curl \
      zlib-devel libxml2-devel libzstd-devel
    ;;
  opensuse*|sles)
    echo "==> Installing prerequisites via zypper (${ID})..."
    "${SUDO[@]}" zypper --non-interactive install \
      gcc-c++ cmake ninja python3 git curl lld zlib-devel libzstd-devel
    ;;
  *)
    echo "error: unsupported distribution '${ID}'. Install C++20 compiler, cmake>=3.20, ninja, python3>=3.9, and git manually, or use environment.yml with conda/mamba." >&2
    exit 1
    ;;
esac

echo "==> System prerequisites installed. Next run: ./scripts/install-llvm-flang.sh"
