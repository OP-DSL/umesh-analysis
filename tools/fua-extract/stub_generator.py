#!/usr/bin/env python3
"""Curated and automatic Fortran stub .mod / .inc generator for external libs."""

from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

from dep_graph import SourceUnitInfo


@dataclass
class GeneratedStub:
    module_name: str
    category: str  # mpi | omp | io | external_stub
    source_path: Path


CURATED_OMP_LIB = """\
module omp_lib
  implicit none
contains
  integer function omp_get_max_threads()
    omp_get_max_threads = 1
  end function omp_get_max_threads
  integer function omp_get_num_threads()
    omp_get_num_threads = 1
  end function omp_get_num_threads
  integer function omp_get_thread_num()
    omp_get_thread_num = 0
  end function omp_get_thread_num
  double precision function omp_get_wtime()
    omp_get_wtime = 0.0d0
  end function omp_get_wtime
end module omp_lib
"""

CURATED_MPI = """\
module mpi
  implicit none
  integer, parameter :: MPI_COMM_WORLD = 0, MPI_COMM_NULL = -1, MPI_COMM_SELF = 1
  integer, parameter :: MPI_SUCCESS = 0, MPI_PROC_NULL = -2, MPI_ANY_SOURCE = -1
  integer, parameter :: MPI_ANY_TAG = -1, MPI_UNDEFINED = -32766
  integer, parameter :: MPI_REQUEST_NULL = 0, MPI_DATATYPE_NULL = 0, MPI_OP_NULL = 0
  integer, parameter :: MPI_INFO_NULL = 0, MPI_GROUP_NULL = 0, MPI_ERRHANDLER_NULL = 0
  integer, parameter :: MPI_STATUS_SIZE = 5, MPI_SOURCE = 1, MPI_TAG = 2, MPI_ERROR = 3
  integer, parameter :: MPI_STATUS_IGNORE(MPI_STATUS_SIZE) = 0
  integer, parameter :: MPI_STATUSES_IGNORE(MPI_STATUS_SIZE, 1) = 0
  integer, parameter :: MPI_INTEGER = 1, MPI_INTEGER1 = 1, MPI_INTEGER2 = 1
  integer, parameter :: MPI_INTEGER4 = 1, MPI_INTEGER8 = 2
  integer, parameter :: MPI_REAL = 3, MPI_REAL4 = 3, MPI_REAL8 = 4, MPI_REAL16 = 4
  integer, parameter :: MPI_DOUBLE_PRECISION = 4, MPI_LOGICAL = 5, MPI_CHARACTER = 6
  integer, parameter :: MPI_LOGICAL1 = 5, MPI_LOGICAL4 = 5
  integer, parameter :: MPI_COMPLEX = 9, MPI_DOUBLE_COMPLEX = 10
  integer, parameter :: MPI_BYTE = 7, MPI_PACKED = 8, MPI_UB = 11, MPI_LB = 12
  integer, parameter :: MPI_SUM = 1, MPI_MIN = 2, MPI_MAX = 3, MPI_PROD = 4
  integer, parameter :: MPI_LAND = 5, MPI_LOR = 6, MPI_LXOR = 7
  integer, parameter :: MPI_BAND = 8, MPI_BOR = 9, MPI_BXOR = 10
  integer, parameter :: MPI_MINLOC = 11, MPI_MAXLOC = 12, MPI_REPLACE = 13
  integer, parameter :: MPI_ADDRESS_KIND = 8, MPI_OFFSET_KIND = 8, MPI_COUNT_KIND = 8
  integer, parameter :: MPI_BOTTOM = 0, MPI_IN_PLACE = 0
  integer, parameter :: MPI_THREAD_SINGLE = 0, MPI_THREAD_FUNNELED = 1
  integer, parameter :: MPI_THREAD_SERIALIZED = 2, MPI_THREAD_MULTIPLE = 3
  integer, parameter :: MPI_MAX_PROCESSOR_NAME = 256, MPI_MAX_ERROR_STRING = 512
  external :: mpi_init, mpi_init_thread, mpi_finalize, mpi_initialized, mpi_finalized, mpi_abort
  external :: mpi_comm_rank, mpi_comm_size, mpi_comm_dup, mpi_comm_free, mpi_comm_split
  external :: mpi_barrier, mpi_bcast, mpi_reduce, mpi_allreduce, mpi_gather, mpi_allgather
  external :: mpi_gatherv, mpi_allgatherv, mpi_scatter, mpi_scatterv, mpi_alltoall, mpi_alltoallv
  external :: mpi_send, mpi_recv, mpi_isend, mpi_irecv, mpi_sendrecv, mpi_ssend, mpi_rsend
  external :: mpi_wait, mpi_waitall, mpi_waitany, mpi_test, mpi_testall, mpi_start, mpi_startall
  external :: mpi_type_indexed, mpi_type_create_struct, mpi_type_struct, mpi_type_vector
  external :: mpi_type_contiguous, mpi_type_commit, mpi_type_free, mpi_type_hindexed
  external :: mpi_type_create_hindexed, mpi_type_create_subarray, mpi_type_size, mpi_type_extent
  external :: mpi_get_address, mpi_address, mpi_op_create, mpi_op_free
  external :: mpi_error_string, mpi_get_processor_name, mpi_pack, mpi_unpack, mpi_pack_size
  double precision, external :: mpi_wtime, mpi_wtick
end module mpi
"""

CURATED_SILO_INC = """\
      integer, parameter :: DB_CLOBBER = 0, DB_NOCLOBBER = 1
      integer, parameter :: DB_PDB = 0, DB_HDF5 = 1, DB_LOCAL = 0
      integer, parameter :: DB_F77NULL = 0, DB_F77NULLSTRING = 0
      integer, parameter :: DB_QUAD_CURV = 110, DB_QUAD_RECT = 111
      integer, parameter :: DB_UCDMESH = 100, DB_UCDVAR = 101
      integer, parameter :: DB_ZONECENT = 111, DB_NODECENT = 110
      integer, parameter :: DB_ZONETYPE_QUAD = 10
      integer, parameter :: DB_DOUBLE = 20, DB_FLOAT = 19, DB_INT = 16
      integer, parameter :: DB_CARTESIAN = 120, DB_COLLINEAR = 130
      integer, parameter :: DB_NONCOLLINEAR = 131
      integer, parameter :: DBOPT_DTIME = 264, DBOPT_CYCLE = 263
      integer, parameter :: DBOPT_XLABEL = 265, DBOPT_YLABEL = 266
      integer, parameter :: DBOPT_ZLABEL = 267, DBOPT_XUNITS = 268
      integer, parameter :: DBOPT_YUNITS = 269, DBOPT_ZUNITS = 270
      integer, parameter :: DBOPT_LO_OFFSET = 271, DBOPT_HI_OFFSET = 272
      integer, parameter :: DBOPT_COORDSYS = 262, DBOPT_ORIGIN = 273
      integer, parameter :: DBOPT_NSPACE = 274, DBOPT_MATNOS = 275
      integer, parameter :: DBOPT_MATNAMES = 276, DBOPT_ALLOWMAT0 = 277
      integer, parameter :: DBOPT_MIX_VALUE = 278, DBOPT_CLEANONLY = 279
      integer, parameter :: DBOPT_USE_LONG_OPTIONS = 280
      integer, parameter :: DBOPT_NMATNOS = 281, DBOPT_MMESH_NAME = 282
      integer, parameter :: DB_F77_NULL = 0
      integer :: dbcreate, dbclose, dbmkoptlist, dbfreeoptlist
      integer :: dbaddiopt, dbadddopt, dbaddcopt, dbaddcaopt, dbputqm, dbputqv1
      integer :: dbputmat, dbputum, dbputuv1, dbputzl, dbputzl2
      integer :: dbmkdir, dbsetdir, dbset2dstrlen, dbsetdepwarn
      integer :: dbopen, dbgetqm, dbgetqv1, dbputmmesh, dbputmvar, dbputmmat
      external :: dbcreate, dbclose, dbmkoptlist, dbfreeoptlist
      external :: dbaddiopt, dbadddopt, dbaddcopt, dbaddcaopt, dbputqm, dbputqv1
      external :: dbputmat, dbputum, dbputuv1, dbputzl, dbputzl2
      external :: dbmkdir, dbsetdir, dbset2dstrlen, dbsetdepwarn
      external :: dbopen, dbgetqm, dbgetqv1, dbputmmesh, dbputmvar, dbputmmat
"""


def classify_external_module(mod_name: str) -> str:
    low = mod_name.lower()
    if low in {"mpi", "mpi_f08"} or low.startswith("mpi_"):
        return "mpi"
    if low in {"omp_lib", "omp_lib_kinds"} or low.startswith("omp_"):
        return "omp"
    if any(k in low for k in ("hdf5", "h5", "netcdf", "nf90", "silo", "typhonio", "tio", "adios")):
        return "io"
    return "external_stub"


def infer_symbol_kinds(
    mod_name: str, symbols: set[str], units: Iterable[SourceUnitInfo]
) -> dict[str, str]:
    """Infer whether each imported symbol is a type, procedure, or integer constant."""
    kinds: dict[str, str] = {s: "external" for s in symbols}
    if not symbols:
        return kinds

    # Scan only files that USE mod_name.
    mod_low = mod_name.lower()
    for unit in units:
        if not any(u.module == mod_low for u in unit.uses):
            continue
        text = unit.path.read_text(encoding="utf-8", errors="replace")
        for sym in symbols:
            if re.search(rf"\btype\s*\(\s*{re.escape(sym)}\s*\)", text, re.IGNORECASE):
                kinds[sym] = "type"
            elif re.search(rf"\bcall\s+{re.escape(sym)}\b", text, re.IGNORECASE):
                kinds[sym] = "external"
            elif re.search(
                rf"\bkind\s*=\s*{re.escape(sym)}\b", text, re.IGNORECASE
            ):
                kinds[sym] = "param"
    return kinds


RE_TYPE_DEF = re.compile(
    r"^\s*type(?:\s*,[^:]*)?\s*(?:::\s*|\s+)([A-Za-z_]\w*)\b", re.IGNORECASE
)
RE_TYPE_VAR_DECL = re.compile(r"^\s*type\s*\(", re.IGNORECASE)
RE_END_TYPE = re.compile(r"^\s*end\s*type\b", re.IGNORECASE)
RE_INTERFACE_START = re.compile(
    r"^\s*(?:abstract\s+)?interface(?:\s+([A-Za-z_]\w*))?\b", re.IGNORECASE
)
RE_END_INTERFACE = re.compile(r"^\s*end\s*interface\b", re.IGNORECASE)
RE_CONTAINS = re.compile(r"^\s*contains\s*(?:!.*)?$", re.IGNORECASE)
RE_END_MODULE = re.compile(r"^\s*end\s*module\b", re.IGNORECASE)
RE_END_PROC = re.compile(r"^\s*end\s*(?:subroutine|function)\b", re.IGNORECASE)
RE_PROC_DEF = re.compile(
    r"^\s*(?:(?:pure|impure|elemental|recursive|module)\s+)*"
    r"(?P<ret>(?:integer|real|double\s+precision|logical|complex|type\s*\([^)]*\))(?:\s*\([^)]*\))?)?"
    r"\s*(?P<kind>subroutine|function)\s+(?P<name>[A-Za-z_]\w*)\b",
    re.IGNORECASE,
)


def extract_module_spec_stub(mod_name: str, source_path: Path) -> str | None:
    """Extract the specification part (USEs, derived TYPE definitions, parameters,
    module variables) of a failed module before CONTAINS, replacing contained
    procedure bodies with lightweight `external` declarations."""
    try:
        raw_lines = source_path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return None

    low = mod_name.lower()
    in_mod = False
    in_contains = False
    in_type = False
    in_type_contains = False
    interface_depth = 0
    proc_depth = 0
    in_proc_contains = False
    spec_lines: list[str] = []
    interface_names: set[str] = set()
    contained_procs: list[tuple[str, str]] = []  # (name, optional_scalar_ret_type)
    mod_start_re = re.compile(
        rf"^\s*module\s+{re.escape(low)}\b", re.IGNORECASE
    )

    for line in raw_lines:
        stripped = line.strip()
        if not in_mod:
            if mod_start_re.match(line):
                in_mod = True
                spec_lines.append(line)
            continue

        if not in_contains:
            if interface_depth == 0 and not in_type and RE_END_MODULE.match(line):
                break
            if RE_INTERFACE_START.match(line):
                m_if = RE_INTERFACE_START.match(line)
                if m_if and m_if.group(1):
                    interface_names.add(m_if.group(1).lower())
                interface_depth += 1
                spec_lines.append(line)
                continue
            if interface_depth > 0:
                if RE_END_INTERFACE.match(line):
                    interface_depth -= 1
                if re.match(r"^\s*module\s+procedure\b", line, re.IGNORECASE):
                    spec_lines.append(f"! [fua-extract fallback] {line}")
                else:
                    spec_lines.append(line)
                continue

            if not in_type and not RE_TYPE_VAR_DECL.match(line) and RE_TYPE_DEF.match(line):
                in_type = True
                in_type_contains = False
                spec_lines.append(line)
                continue
            if in_type:
                if RE_END_TYPE.match(line):
                    in_type = False
                    in_type_contains = False
                    spec_lines.append(line)
                    continue
                if RE_CONTAINS.match(line):
                    in_type_contains = True
                    spec_lines.append(f"! [fua-extract fallback] {line}")
                    continue
                if in_type_contains:
                    spec_lines.append(f"! [fua-extract fallback] {line}")
                    continue
                spec_lines.append(line)
                continue

            if RE_CONTAINS.match(line):
                in_contains = True
                continue
            if re.match(r"^\s*#\s*error\b", stripped, re.IGNORECASE):
                spec_lines.append(f"! [fua-extract fallback] ignored: {stripped}")
                continue
            spec_lines.append(line)
        else:
            if proc_depth == 0 and RE_END_MODULE.match(line):
                break
            if RE_END_PROC.match(line):
                if proc_depth > 0:
                    proc_depth -= 1
                if proc_depth == 0:
                    in_proc_contains = False
                continue
            if proc_depth > 0 and RE_CONTAINS.match(line):
                in_proc_contains = True
                continue
            m = RE_PROC_DEF.match(line)
            if m:
                if proc_depth == 0 and not in_proc_contains:
                    ret = (m.group("ret") or "").strip() if m.group("kind").lower() == "function" else ""
                    contained_procs.append((m.group("name"), ret))
                proc_depth += 1

    if not in_mod or not spec_lines:
        return None

    filtered = list(spec_lines)
    seen_procs: set[str] = set(interface_names)
    for proc, ret in contained_procs:
        pl = proc.lower()
        if pl not in seen_procs:
            seen_procs.add(pl)
            if ret:
                filtered.append(f"  {ret}, external :: {proc}")
            else:
                filtered.append(f"  external :: {proc}")
    filtered.append(f"end module {mod_name}")
    return "\n".join(filtered) + "\n"


def extract_defined_types_from_source(source_path: Path | None) -> set[str]:
    """Scan a Fortran source file for derived type names defined via `type :: Name`."""
    found: set[str] = set()
    if not source_path or not source_path.is_file():
        return found
    try:
        text = source_path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return found
    for line in text.splitlines():
        if re.match(r"^\s*type\s*\(", line, re.IGNORECASE):
            continue
        m = RE_TYPE_DEF.match(line)
        if m:
            found.add(m.group(1).lower())
    return found


def generate_module_stub(
    mod_name: str,
    symbols: set[str],
    units: Iterable[SourceUnitInfo],
    stub_dir: Path,
    failed_source: Path | None = None,
) -> GeneratedStub:
    stub_dir.mkdir(parents=True, exist_ok=True)
    low = mod_name.lower()
    category = classify_external_module(low)
    stub_path = stub_dir / f"stub_{low}.f90"

    if low == "omp_lib":
        stub_path.write_text(CURATED_OMP_LIB, encoding="utf-8")
        return GeneratedStub(low, "omp", stub_path)
    if low in {"mpi", "mpi_f08"}:
        src = CURATED_MPI.replace("module mpi", f"module {low}")
        stub_path.write_text(src, encoding="utf-8")
        return GeneratedStub(low, "mpi", stub_path)

    all_symbols = set(symbols)
    units_list = list(units)
    for u in units_list:
        for use in u.uses:
            if use.module == low:
                all_symbols.update(use.only_symbols)

    defined_types = extract_defined_types_from_source(failed_source)
    all_symbols.update(defined_types)

    kinds = infer_symbol_kinds(low, all_symbols, units_list)
    for tname in defined_types:
        kinds[tname] = "type"

    lines = [f"module {low}", "  implicit none"]
    for sym, kind in sorted(kinds.items()):
        if kind == "type":
            lines.append(f"  type, public :: {sym}")
            lines.append("    integer :: fua_stub_field = 0")
            lines.append(f"  end type {sym}")
        elif kind == "param":
            lines.append(f"  integer, parameter, public :: {sym} = 4")
        else:
            lines.append(f"  external :: {sym}")
    lines.append(f"end module {low}")
    stub_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return GeneratedStub(low, category, stub_path)


def generate_missing_include_stubs(
    units: Iterable[SourceUnitInfo], include_dirs: list[Path], stub_dir: Path
) -> list[Path]:
    """Generate curated stubs for missing Fortran INCLUDE files like silo.inc."""
    created: list[Path] = []
    seen: set[str] = set()
    for unit in units:
        for inc in unit.includes:
            if inc in seen:
                continue
            seen.add(inc)
            exists = any((d / inc).is_file() for d in include_dirs) or (
                unit.path.parent / inc
            ).is_file()
            if exists:
                continue
            stub_dir.mkdir(parents=True, exist_ok=True)
            out_path = stub_dir / inc
            out_path.parent.mkdir(parents=True, exist_ok=True)
            if Path(inc).name.lower() == "silo.inc":
                out_path.write_text(CURATED_SILO_INC, encoding="utf-8")
            else:
                out_path.write_text("! Auto-generated empty include stub by fua-extract\n", encoding="utf-8")
            created.append(out_path)
    return created
