#!/usr/bin/env bash
# Prepare a self-contained offline bundle on an internet-connected machine so
# umesh-analysis + LLVM/MLIR/Flang can be built on an air-gapped / proprietary
# system with zero internet access.
#
# Usage:
#   ./scripts/prepare-offline-bundle.sh --out /tmp/umesh-offline-bundle [--llvm-tag llvmorg-23.1.6]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

LLVM_TAG="${LLVM_TAG:-llvmorg-23.1.6}"
OUT_DIR=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --out) OUT_DIR="$2"; shift 2 ;;
    --llvm-tag) LLVM_TAG="$2"; shift 2 ;;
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

if [[ -z "$OUT_DIR" ]]; then
  echo "error: --out DIR is required." >&2
  exit 1
fi

mkdir -p "${OUT_DIR}"

LLVM_TARBALL="${OUT_DIR}/llvm-project-${LLVM_TAG}.tar.gz"
LLVM_URL="https://github.com/llvm/llvm-project/archive/refs/tags/${LLVM_TAG}.tar.gz"

echo "==> Downloading ${LLVM_URL}..."
curl -fL "${LLVM_URL}" -o "${LLVM_TARBALL}"

if command -v sha256sum >/dev/null 2>&1; then
  (cd "${OUT_DIR}" && sha256sum "$(basename "${LLVM_TARBALL}")" > SHA256SUMS)
fi

SRC_TARBALL="${OUT_DIR}/umesh-analysis-src.tar.gz"
echo "==> Archiving umesh-analysis repository into ${SRC_TARBALL}..."
if git -C "${REPO_ROOT}" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  git -C "${REPO_ROOT}" archive --format=tar.gz --prefix=umesh-analysis/ HEAD -o "${SRC_TARBALL}"
else
  tar -czf "${SRC_TARBALL}" \
    --exclude='./build' --exclude='./build-*' --exclude='./third_party' \
    --exclude='./.git' --exclude='__pycache__' \
    -C "${REPO_ROOT}" .
fi

cat > "${OUT_DIR}/BUILD_OFFLINE.sh" <<EOF
#!/usr/bin/env bash
set -euo pipefail
BUNDLE_DIR="\$(cd "\$(dirname "\${BASH_SOURCE[0]}")" && pwd)"
WORK_DIR="\${1:-\${PWD}/umesh-analysis-build}"
mkdir -p "\${WORK_DIR}"

echo "==> Extracting sources into \${WORK_DIR}..."
tar -xzf "\${BUNDLE_DIR}/umesh-analysis-src.tar.gz" -C "\${WORK_DIR}"
mkdir -p "\${WORK_DIR}/llvm-project-${LLVM_TAG}"
tar -xzf "\${BUNDLE_DIR}/llvm-project-${LLVM_TAG}.tar.gz" \\
  --strip-components=1 -C "\${WORK_DIR}/llvm-project-${LLVM_TAG}"

REPO="\${WORK_DIR}/umesh-analysis"
if [[ ! -f "\${REPO}/CMakeLists.txt" ]]; then
  REPO="\${WORK_DIR}"
fi

"\${REPO}/scripts/install-llvm-flang.sh" \\
  --src-dir "\${WORK_DIR}/llvm-project-${LLVM_TAG}" \\
  --prefix "\${WORK_DIR}/llvm-install" \\
  --build-dir "\${WORK_DIR}/llvm-build" \\
  --clean-build

cmake -S "\${REPO}" -B "\${WORK_DIR}/fua-build" -G Ninja \\
  -DCMAKE_BUILD_TYPE=Release \\
  -DFUA_LLVM_PREFIX="\${WORK_DIR}/llvm-install"
cmake --build "\${WORK_DIR}/fua-build" -j
ctest --test-dir "\${WORK_DIR}/fua-build" --output-on-failure
EOF
chmod +x "${OUT_DIR}/BUILD_OFFLINE.sh"

echo "==> Offline bundle ready at ${OUT_DIR}"
ls -lh "${OUT_DIR}"
