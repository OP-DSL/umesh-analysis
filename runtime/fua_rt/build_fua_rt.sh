#!/usr/bin/env bash
# Build libfua_rt.a, fua_rt_mod.mod, and optional libfua_rt_preload.so using
# your native HPC compilers (Cray ftn/cc, Intel ifx/ifort + icx/icc, or GNU).
#
# Usage:
#   ./build_fua_rt.sh                         # auto-detects ftn/ifx/ifort/gfortran
#   FC=ftn CC=cc ./build_fua_rt.sh            # Cray environment
#   FC=ifx CC=icx ./build_fua_rt.sh           # Intel oneAPI
#   FC=ifort CC=icc ./build_fua_rt.sh         # Classic Intel Fortran
#   FC=gfortran CC=gcc ./build_fua_rt.sh      # GNU toolchain

set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ -z "${FC:-}" ]]; then
  for cand in ftn ifx ifort gfortran flang; do
    if command -v "$cand" >/dev/null 2>&1; then
      FC="$cand"
      break
    fi
  done
fi
if [[ -z "${CC:-}" ]]; then
  for cand in cc icx icc gcc clang; do
    if command -v "$cand" >/dev/null 2>&1; then
      CC="$cand"
      break
    fi
  done
fi
AR="${AR:-ar}"

if [[ -z "${FC:-}" || -z "${CC:-}" ]]; then
  echo "error: set FC and CC (e.g. FC=ftn CC=cc ./build_fua_rt.sh)" >&2
  exit 1
fi

CFLAGS="${CFLAGS:--O2 -fPIC -pthread}"
FFLAGS_EXTRA="${FFLAGS:-}"
read -r -a CFLAGS_ARR <<< "${CFLAGS}"
read -r -a FFLAGS_ARR <<< "${FFLAGS_EXTRA}"

echo "==> Building FUA runtime in ${DIR}"
echo "    FC=${FC}  CC=${CC}"

"${CC}" "${CFLAGS_ARR[@]}" -I"${DIR}" -c "${DIR}/fua_rt.c" -o "${DIR}/fua_rt.o"

"${CC}" "${CFLAGS_ARR[@]}" -I"${DIR}" -c "${DIR}/fua_rt_own.c" -o "${DIR}/fua_rt_own.o"
"${CC}" "${CFLAGS_ARR[@]}" -I"${DIR}" -c "${DIR}/fua_rt_trace.c" -o "${DIR}/fua_rt_trace.o"

OBJS=("${DIR}/fua_rt.o" "${DIR}/fua_rt_own.o" "${DIR}/fua_rt_trace.o")
if [[ -f "${DIR}/fua_rt_table.c" ]]; then
  "${CC}" "${CFLAGS_ARR[@]}" -I"${DIR}" -c "${DIR}/fua_rt_table.c" -o "${DIR}/fua_rt_table.o"
  OBJS+=("${DIR}/fua_rt_table.o")
else
  cat > "${DIR}/fua_rt_table_empty.c" <<'EOF'
#include "fua_rt.h"
const int32_t fua_rt_num_loops = 0;
const fua_rt_loop_meta_t fua_rt_loop_table[1] = {{0}};
const int32_t fua_rt_num_procs = 0;
const fua_rt_proc_meta_t fua_rt_proc_table[1] = {{0}};
const char *const fua_rt_project_name = "unknown";
EOF
  "${CC}" "${CFLAGS_ARR[@]}" -I"${DIR}" -c "${DIR}/fua_rt_table_empty.c" -o "${DIR}/fua_rt_table_empty.o"
  OBJS+=("${DIR}/fua_rt_table_empty.o")
fi

# Compile Fortran module inside ${DIR} so .mod lands directly in ${DIR}
# across Cray ftn (PrgEnv-intel/cray/gnu), Intel ifx/ifort, gfortran, and flang.
# Uppercase .F90 triggers automatic preprocessing on every Fortran compiler.
if (( ${#FFLAGS_ARR[@]} > 0 )); then
  (cd "${DIR}" && "${FC}" -O2 -fPIC "${FFLAGS_ARR[@]}" -c "${DIR}/fua_rt_mod.F90" -o "${DIR}/fua_rt_mod.o")
else
  (cd "${DIR}" && "${FC}" -O2 -fPIC -c "${DIR}/fua_rt_mod.F90" -o "${DIR}/fua_rt_mod.o")
fi
OBJS+=("${DIR}/fua_rt_mod.o")

"${AR}" rcs "${DIR}/libfua_rt.a" "${OBJS[@]}"
echo "    Built: ${DIR}/libfua_rt.a and ${DIR}/fua_rt_mod.mod"

# Best-effort build of optional LD_PRELOAD heap interval tracker
if [[ -f "${DIR}/fua_rt_alloc_hook.c" ]]; then
  if "${CC}" -O2 -fPIC -shared "${DIR}/fua_rt_alloc_hook.c" \
      -o "${DIR}/libfua_rt_preload.so" -ldl 2>/dev/null; then
    echo "    Built: ${DIR}/libfua_rt_preload.so (optional LD_PRELOAD heap tracker)"
  else
    echo "    Note: skipped optional libfua_rt_preload.so (not required for core tracking)"
  fi
fi

echo ""
echo "Add to your build flags:"
echo "  Fortran compile flag: -I${DIR}"
echo "  Link flag:            ${DIR}/libfua_rt.a -lpthread"
echo "  (optional LD_PRELOAD: also link with -Wl,--export-dynamic)"
echo "  Ownership rehearsal:  FUA_RT_OWNERSHIP=1 LD_PRELOAD=${DIR}/libfua_rt_preload.so ./app"
