#!/usr/bin/env python3
"""Curated and automatic Fortran stub .mod / .inc generator for external libs."""

from __future__ import annotations

import re
import sys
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

CURATED_MPIF_H = """\
      integer, parameter :: MPI_COMM_WORLD = 0, MPI_COMM_NULL = -1
      integer, parameter :: MPI_COMM_SELF = 1, MPI_SUCCESS = 0
      integer, parameter :: MPI_PROC_NULL = -2, MPI_ANY_SOURCE = -1
      integer, parameter :: MPI_ANY_TAG = -1, MPI_UNDEFINED = -32766
      integer, parameter :: MPI_REQUEST_NULL = 0, MPI_DATATYPE_NULL = 0
      integer, parameter :: MPI_OP_NULL = 0, MPI_INFO_NULL = 0
      integer, parameter :: MPI_GROUP_NULL = 0, MPI_ERRHANDLER_NULL = 0
      integer, parameter :: MPI_STATUS_SIZE = 5, MPI_SOURCE = 1
      integer, parameter :: MPI_TAG = 2, MPI_ERROR = 3
      integer, parameter :: MPI_INTEGER = 1, MPI_INTEGER1 = 1
      integer, parameter :: MPI_INTEGER2 = 1, MPI_INTEGER4 = 1
      integer, parameter :: MPI_INTEGER8 = 2, MPI_REAL = 3
      integer, parameter :: MPI_REAL4 = 3, MPI_REAL8 = 4
      integer, parameter :: MPI_REAL16 = 4, MPI_DOUBLE_PRECISION = 4
      integer, parameter :: MPI_LOGICAL = 5, MPI_CHARACTER = 6
      integer, parameter :: MPI_COMPLEX = 9, MPI_DOUBLE_COMPLEX = 10
      integer, parameter :: MPI_BYTE = 7, MPI_PACKED = 8
      integer, parameter :: MPI_SUM = 1, MPI_MIN = 2, MPI_MAX = 3
      integer, parameter :: MPI_PROD = 4, MPI_LAND = 5, MPI_LOR = 6
      integer, parameter :: MPI_LXOR = 7, MPI_BAND = 8, MPI_BOR = 9
      integer, parameter :: MPI_BXOR = 10, MPI_MINLOC = 11
      integer, parameter :: MPI_MAXLOC = 12, MPI_REPLACE = 13
      integer, parameter :: MPI_ADDRESS_KIND = 8, MPI_OFFSET_KIND = 8
      integer, parameter :: MPI_COUNT_KIND = 8, MPI_BOTTOM = 0
      integer, parameter :: MPI_IN_PLACE = 0, MPI_THREAD_SINGLE = 0
      integer, parameter :: MPI_THREAD_FUNNELED = 1
      integer, parameter :: MPI_THREAD_SERIALIZED = 2
      integer, parameter :: MPI_THREAD_MULTIPLE = 3
      integer, parameter :: MPI_MAX_PROCESSOR_NAME = 256
      integer, parameter :: MPI_MAX_ERROR_STRING = 512
      integer :: MPI_STATUS_IGNORE(MPI_STATUS_SIZE)
      integer :: MPI_STATUSES_IGNORE(MPI_STATUS_SIZE, 1)
      double precision, external :: mpi_wtime, mpi_wtick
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
RE_BARE_END = re.compile(r"^\s*end\s*(?:!.*)?$", re.IGNORECASE)
RE_PROC_DEF = re.compile(
    r"^\s*(?:(?:pure|impure|elemental|recursive|module)\s+)*"
    r"(?P<ret>(?:integer|real|double\s+precision|logical|complex|character|type\s*\([^)]*\)|class\s*\([^)]*\))(?:\s*\([^)]*\)|\s*\*\s*(?:\d+|\([^)]*\)))?)?"
    r"\s*(?P<kind>subroutine|function)\s+(?P<name>[A-Za-z_]\w*)\b",
    re.IGNORECASE,
)
RE_SCALAR_EXTERNAL_RET = re.compile(
    r"^(?:integer|real|double\s+precision|logical|complex|type\s*\([^)]*\))(?:\s*\([^)]*\))?$",
    re.IGNORECASE,
)
RE_CPP_IF = re.compile(r"^\s*#\s*if(?:def|ndef)?\b", re.IGNORECASE)
RE_CPP_ELSE = re.compile(r"^\s*#\s*(?:else|elif)\b", re.IGNORECASE)
RE_CPP_ENDIF = re.compile(r"^\s*#\s*endif\b", re.IGNORECASE)
RE_CPP_ERROR = re.compile(r"^\s*#\s*error\b", re.IGNORECASE)

RE_SPEC_TYPE_DECL = re.compile(
    r"^\s*(?:"
    r"(?:integer|real|double\s*precision|double\s*complex|complex|logical|character|byte)\s*(?:\(|::|,|\*|[A-Za-z_])"
    r"|(?:type|class)\s*\("
    r"|procedure\s*(?:\(|::|,)"
    r")",
    re.IGNORECASE,
)
RE_SPEC_ATTR_DECL = re.compile(
    r"^\s*(?:use|import|implicit|allocatable|asynchronous|bind|codimension|common|contiguous|"
    r"data|dimension|equivalence|external|intent|intrinsic|namelist|optional|parameter|"
    r"pointer|private|protected|public|save|sequence|target|value|volatile)\b",
    re.IGNORECASE,
)
RE_SIMPLE_ASSIGN = re.compile(
    r"^\s*[A-Za-z_]\w*\s*(?:\([^)]*\)\s*)?(?:=>|=(?!=))", re.IGNORECASE
)


def _strip_fortran_comment_inline(line: str) -> str:
    in_s = False
    in_d = False
    for idx, ch in enumerate(line):
        if ch == "'" and not in_d:
            in_s = not in_s
        elif ch == '"' and not in_s:
            in_d = not in_d
        elif ch == "!" and not in_s and not in_d:
            return line[:idx]
    return line


def _group_logical_statements(raw_lines: list[str]) -> list[tuple[str, str, list[str]]]:
    """Group free-form Fortran lines into (kind, joined_code, orig_lines) records."""
    records: list[tuple[str, str, list[str]]] = []
    buf_code = ""
    buf_raw: list[str] = []

    def flush() -> None:
        nonlocal buf_code, buf_raw
        if buf_raw:
            records.append(("stmt", buf_code.strip(), buf_raw))
            buf_code = ""
            buf_raw = []

    for line in raw_lines:
        stripped = line.strip()
        if not buf_raw and stripped.startswith("#"):
            records.append(("cpp", stripped, [line]))
            continue
        code = _strip_fortran_comment_inline(line).rstrip()
        if not code.strip():
            if buf_raw:
                buf_raw.append(line)
            else:
                records.append(("comment", "", [line]))
            continue
        if buf_raw:
            cont = code.lstrip()
            if cont.startswith("&"):
                cont = cont[1:]
            buf_code += " " + cont
            buf_raw.append(line)
        else:
            buf_code = code
            buf_raw = [line]
        if buf_code.rstrip().endswith("&"):
            buf_code = buf_code.rstrip()[:-1]
        else:
            flush()
    flush()
    return records


def _is_fortran_spec_stmt(stmt_text: str) -> bool:
    """Return True if `stmt_text` is a Fortran specification/declaration statement."""
    if RE_SPEC_TYPE_DECL.match(stmt_text):
        return True
    if RE_SPEC_ATTR_DECL.match(stmt_text):
        # Reject executable assignments to variables named `value`, `target`, `data`, etc.
        if "::" not in stmt_text and RE_SIMPLE_ASSIGN.match(stmt_text):
            return False
        return True
    return False


def extract_module_interface_stub(mod_name: str, source_path: Path) -> str | None:
    """Extract a failed module's full specification part (including derived types WITH
    type-bound procedures and generic interfaces) PLUS body-stripped CONTAINS module
    procedures (keeping only signatures and dummy-argument/specification declarations).

    This lets downstream files compile calls such as `call grad%init(...)` or
    `call grad%free()` cleanly even when the module failed inside a procedure body.
    """
    try:
        raw_lines = source_path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return None

    low = mod_name.lower()
    mod_start_re = re.compile(rf"^\s*module\s+{re.escape(low)}\b", re.IGNORECASE)
    records = _group_logical_statements(raw_lines)

    in_mod = False
    in_contains = False
    in_type = False
    interface_depth = 0
    out_lines: list[str] = []

    # State while inside module-level CONTAINS
    proc_depth = 0
    cur_proc_kind = ""
    cur_proc_name = ""
    in_body = False
    proc_type_depth = 0
    proc_iface_depth = 0
    cpp_stack: list[bool] = []

    for kind, stmt_text, orig_lines in records:
        if not in_mod:
            if kind == "stmt" and mod_start_re.match(stmt_text):
                in_mod = True
                out_lines.extend(orig_lines)
            continue

        if not in_contains:
            if kind == "cpp":
                if RE_CPP_ERROR.match(stmt_text):
                    out_lines.append(f"! [fua-extract fallback] ignored: {stmt_text}")
                else:
                    out_lines.extend(orig_lines)
                continue
            if kind == "comment":
                out_lines.extend(orig_lines)
                continue
            if interface_depth == 0 and not in_type and RE_END_MODULE.match(stmt_text):
                break
            if RE_INTERFACE_START.match(stmt_text):
                interface_depth += 1
                out_lines.extend(orig_lines)
                continue
            if interface_depth > 0:
                if RE_END_INTERFACE.match(stmt_text):
                    interface_depth -= 1
                out_lines.extend(orig_lines)
                continue
            if not in_type and not RE_TYPE_VAR_DECL.match(stmt_text) and RE_TYPE_DEF.match(stmt_text):
                in_type = True
                out_lines.extend(orig_lines)
                continue
            if in_type:
                if RE_END_TYPE.match(stmt_text):
                    in_type = False
                # Preserve derived type fields AND type-bound procedure bindings verbatim!
                out_lines.extend(orig_lines)
                continue
            if RE_CONTAINS.match(stmt_text):
                in_contains = True
                out_lines.extend(orig_lines)
                continue
            out_lines.extend(orig_lines)
            continue

        # Inside module-level CONTAINS: keep only procedure signatures + specification parts.
        if proc_depth == 0:
            if kind == "cpp":
                if RE_CPP_ERROR.match(stmt_text):
                    out_lines.append(f"! [fua-extract fallback] ignored: {stmt_text}")
                else:
                    out_lines.extend(orig_lines)
                continue
            if kind == "comment":
                continue
            if RE_END_MODULE.match(stmt_text):
                break
            m = RE_PROC_DEF.match(stmt_text)
            if m:
                proc_depth = 1
                cur_proc_kind = m.group("kind").lower()
                cur_proc_name = m.group("name")
                in_body = False
                proc_type_depth = 0
                proc_iface_depth = 0
                cpp_stack = []
                out_lines.extend(orig_lines)
            continue

        # Inside a module procedure (proc_depth >= 1)
        if kind == "cpp":
            if RE_CPP_ERROR.match(stmt_text):
                continue
            if RE_CPP_IF.match(stmt_text):
                emit = proc_depth == 1 and not in_body
                cpp_stack.append(emit)
                if emit:
                    out_lines.extend(orig_lines)
            elif RE_CPP_ELSE.match(stmt_text):
                if cpp_stack and cpp_stack[-1]:
                    out_lines.extend(orig_lines)
                    if proc_depth == 1:
                        in_body = False
            elif RE_CPP_ENDIF.match(stmt_text):
                was_emitted = cpp_stack.pop() if cpp_stack else False
                if was_emitted:
                    out_lines.extend(orig_lines)
            elif proc_depth == 1 and not in_body:
                out_lines.extend(orig_lines)
            continue

        if kind == "comment":
            continue

        if RE_INTERFACE_START.match(stmt_text):
            proc_iface_depth += 1
            if proc_depth == 1 and not in_body:
                out_lines.extend(orig_lines)
            continue
        if proc_iface_depth > 0:
            if RE_END_INTERFACE.match(stmt_text):
                proc_iface_depth -= 1
            if proc_depth == 1 and not in_body:
                out_lines.extend(orig_lines)
            continue

        if not RE_TYPE_VAR_DECL.match(stmt_text) and RE_TYPE_DEF.match(stmt_text):
            proc_type_depth += 1
            if proc_depth == 1 and not in_body:
                out_lines.extend(orig_lines)
            continue
        if proc_type_depth > 0:
            if RE_END_TYPE.match(stmt_text):
                proc_type_depth -= 1
            if proc_depth == 1 and not in_body:
                out_lines.extend(orig_lines)
            continue

        if RE_END_PROC.match(stmt_text) or RE_BARE_END.match(stmt_text):
            proc_depth -= 1
            if proc_depth == 0:
                while cpp_stack:
                    if cpp_stack.pop():
                        out_lines.append("#endif")
                out_lines.append(f"  end {cur_proc_kind} {cur_proc_name}")
            continue

        if RE_PROC_DEF.match(stmt_text):
            proc_depth += 1
            in_body = True
            continue

        if proc_depth == 1 and not in_body:
            if RE_CONTAINS.match(stmt_text):
                in_body = True
            elif _is_fortran_spec_stmt(stmt_text):
                out_lines.extend(orig_lines)
            else:
                in_body = True

    if not in_mod or not out_lines:
        return None
    if proc_depth > 0:
        out_lines.append(f"  end {cur_proc_kind} {cur_proc_name}")
    out_lines.append(f"end module {mod_name}")
    return "\n".join(out_lines) + "\n"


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
                    raw_ret = (m.group("ret") or "").strip()
                    ret = (
                        raw_ret
                        if (m.group("kind").lower() == "function" and RE_SCALAR_EXTERNAL_RET.match(raw_ret))
                        else ""
                    )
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


MAX_INCLUDE_UP_LEVELS = 16


def resolve_include_stub_location(inc: str, stub_dir: Path) -> tuple[Path, Path] | None:
    """Map an INCLUDE name from (untrusted) source text to a stub location that is
    guaranteed to stay inside `stub_dir`.

    Returns (stub_file, search_dir): Flang resolves `search_dir / inc` to `stub_file`,
    so `search_dir` must be passed as `-I`. Leading `../` components are absorbed by
    nesting `search_dir` that many levels below `stub_dir/up<N>/`, so a relative
    include such as `../common/defs.inc` still resolves without ever writing outside
    `stub_dir`. Absolute paths, NUL bytes, and excessive `..` depth are rejected (None).
    """
    if not inc or "\x00" in inc or inc.startswith("/"):
        return None
    parts = [p for p in inc.split("/") if p not in ("", ".")]
    # Collapse inner `a/../b` while counting the `..` that escape the include root.
    norm: list[str] = []
    ups = 0
    for p in parts:
        if p == "..":
            if norm:
                norm.pop()
            else:
                ups += 1
        else:
            norm.append(p)
    if not norm or ups > MAX_INCLUDE_UP_LEVELS:
        return None

    base = stub_dir.resolve()
    search_dir = base / f"up{ups}" if ups else base
    for _ in range(ups):
        search_dir = search_dir / "u"
    stub_file = (search_dir / inc).resolve()
    try:
        stub_file.relative_to(base)
    except ValueError:
        return None
    if stub_file == base:
        return None
    return stub_file, search_dir


def generate_missing_include_stubs(
    units: Iterable[SourceUnitInfo],
    include_dirs: list[Path],
    stub_dir: Path,
    extra_search_dirs: list[Path] | None = None,
) -> list[Path]:
    """Generate curated stubs for missing Fortran INCLUDE files like silo.inc.

    Every stub is written strictly inside `stub_dir` (INCLUDE names come from source
    text and are untrusted). Additional `-I` directories needed to resolve stubs for
    `../`-relative includes are appended to `extra_search_dirs`.
    """
    created: list[Path] = []
    seen: set[str] = set()
    for unit in units:
        for inc in unit.includes:
            if inc in seen:
                continue
            seen.add(inc)
            if "\x00" not in inc:
                exists = any((d / inc).is_file() for d in include_dirs) or (
                    unit.path.parent / inc
                ).is_file()
                if exists:
                    continue
            loc = resolve_include_stub_location(inc, stub_dir)
            if loc is None:
                sys.stderr.write(
                    "warning: not generating a stub for an INCLUDE with an absolute or "
                    f"out-of-tree path in {unit.rel_path}\n"
                )
                continue
            out_path, search_dir = loc
            base = stub_dir.resolve()
            stub_dir.mkdir(parents=True, exist_ok=True)
            out_path.parent.mkdir(parents=True, exist_ok=True)
            if out_path.is_symlink() or (out_path.exists() and not out_path.is_file()):
                continue
            # Ensure intermediate directories traversed by inner `a/../b` segments exist
            # strictly inside `base` so OS-level `open(search_dir / inc)` resolves on Linux.
            cur_dir = search_dir
            for seg in [p for p in inc.split("/")[:-1] if p not in ("", ".")]:
                if seg == "..":
                    cur_dir = cur_dir.parent
                else:
                    cur_dir = cur_dir / seg
                    cur_res = cur_dir.resolve()
                    try:
                        cur_res.relative_to(base)
                    except ValueError:
                        continue
                    if cur_res != base and not cur_res.is_symlink():
                        cur_res.mkdir(parents=True, exist_ok=True)
            if (
                extra_search_dirs is not None
                and search_dir != base
                and search_dir not in extra_search_dirs
            ):
                search_dir.mkdir(parents=True, exist_ok=True)
                extra_search_dirs.append(search_dir)
            inc_low = Path(inc).name.lower()
            if inc_low == "silo.inc":
                out_path.write_text(CURATED_SILO_INC, encoding="utf-8")
            elif inc_low == "mpif.h":
                out_path.write_text(CURATED_MPIF_H, encoding="utf-8")
            else:
                sys.stderr.write(
                    f"warning: created empty stub for missing INCLUDE '{inc}' "
                    f"(referenced by {unit.rel_path}); pass -I <dir> if it exists outside source root\n"
                )
                out_path.write_text("! Auto-generated empty include stub by fua-extract\n", encoding="utf-8")
            created.append(out_path)
    return created
