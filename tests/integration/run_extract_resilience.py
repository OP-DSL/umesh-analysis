#!/usr/bin/env python3
"""Integration test for fua-extract local diagnostics, lenient legacy retry
(LOGICAL ==, #error, short DATE_AND_TIME, implicit REAL->INT), interface/TBP-preserving
fallback module stubs, duplicate module safety, and zero-leak redaction."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def assert_true(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(f"EXTRACT RESILIENCE TEST FAILED: {msg}")
    print(f"  [PASS] {msg}")


MOD_LEGACY_LOGICAL = """\
module mod_legacy_logical
  implicit none
  type :: secret_cell_t
    integer :: ncells = 0
  end type secret_cell_t
contains
  subroutine check_flags(x, found, flag_b, out_val)
    integer, intent(in) :: x
    logical, intent(in) :: found, flag_b
    integer, intent(out) :: out_val
    logical :: done
    out_val = 0
    done = found
    if (found == .true.) then
      out_val = 10
    end if
    if (found.eq..true.) then
      out_val = out_val + 1
    end if
    if (x == 1 .and. found == .true. .and. flag_b /= .false.) then
      out_val = 1
    end if
    if ((x == 2) == found) then
      out_val = 2
    end if
    if (found .eq. .true. .or. flag_b .ne. found) then
      out_val = out_val + 1
    end if
    do while (done == .false.)
      done = .true.
    end do
  end subroutine check_flags
end module mod_legacy_logical
"""

LICENSE_GUARD = """\
module mod_license_guard
  implicit none
#ifndef VENDOR_SECRET_KEY
#  error "Missing VENDOR_SECRET_KEY"
#endif
  integer, parameter :: secret_lic_ok = 1
contains
  subroutine log_timestamp(flag)
    logical, intent(in) :: flag
    integer :: short_vals(6)
    if (flag) call date_and_time(values=short_vals)
  end subroutine log_timestamp
end module mod_license_guard
"""

MOD_REAL_INDEX_GRAD = """\
module mod_real_index_grad
  implicit none
  integer, parameter :: ikind = 4, rkind = 8
  type grad_type
    integer(ikind) :: ndim
    integer(ikind) :: mdim
    real(rkind), allocatable :: dx(:,:)
    real(rkind), allocatable :: dy(:,:)
    real(rkind), allocatable :: dz(:,:)
  contains
    procedure :: init => initializegrad_type
    procedure :: zero => zerograd_type
    procedure :: free => freegrad_type
  end type grad_type
contains
  subroutine initializegrad_type(this, n, m)
    class(grad_type), intent(inout) :: this
    integer(ikind), intent(in) :: n, m
    real(4) :: rn, rm
    rn = real(n)
    rm = real(m)
    this%ndim = n
    this%mdim = m
    allocate(this%dx(rn, rm))
    this%dx(rn, rm) = 0.0d0
  end subroutine initializegrad_type

  subroutine zerograd_type(this)
    class(grad_type), intent(inout) :: this
    if (allocated(this%dx)) this%dx = 0.0d0
  end subroutine zerograd_type

  subroutine freegrad_type(this)
    class(grad_type), intent(inout) :: this
    if (allocated(this%dx)) deallocate(this%dx)
  end subroutine freegrad_type
end module mod_real_index_grad
"""

MOD_BROKEN_TBP = """\
module mod_broken_tbp
  implicit none
  type secret_broken_tbp_t
    integer :: ndim = 0
    real(8), allocatable :: gx(:,:)
  contains
    procedure :: init => init_broken_tbp
    procedure :: zero => zero_broken_tbp
    procedure :: free => free_broken_tbp
  end type secret_broken_tbp_t
contains
  subroutine init_broken_tbp(this, n, m)
    class(secret_broken_tbp_t), intent(inout) :: this
    integer, intent(in) :: n, m
    real(8) :: value
    value = 0.0d0
    this%ndim = n + m
    unknown_secret_var = 42
  end subroutine init_broken_tbp

  subroutine zero_broken_tbp(this)
    class(secret_broken_tbp_t), intent(inout) :: this
    this%ndim = 0
  end subroutine zero_broken_tbp

  subroutine free_broken_tbp(this)
    class(secret_broken_tbp_t), intent(inout) :: this
    if (allocated(this%gx)) deallocate(this%gx)
  end subroutine free_broken_tbp
end module mod_broken_tbp
"""

MOD_DUP_A = """\
module dup_poly_mod
  implicit none
  type :: primary_poly_t
    integer :: nv = 0
  end type primary_poly_t
end module dup_poly_mod
"""

MOD_DUP_B = """\
module dup_poly_mod
  implicit none
  type :: secondary_poly_t
    integer :: nf = 0
  end type secondary_poly_t
end module dup_poly_mod
"""

DOWNSTREAM_USER = """\
module mod_downstream_user
  use mod_legacy_logical, only: secret_cell_t, check_flags
  use mod_license_guard, only: secret_lic_ok
  use mod_real_index_grad, only: grad_type
  use mod_broken_tbp, only: secret_broken_tbp_t
  use dup_poly_mod, only: primary_poly_t
  implicit none
contains
  subroutine console_warn_helper(idx, val)
    integer, intent(in) :: idx
    real(8), intent(in) :: val
    write(*, '(A,I6,F10.3)') 'warn cell=', idx, val
  end subroutine console_warn_helper

  subroutine run_mesh_step(nel, rho, p)
    integer, intent(in) :: nel
    real(8), intent(in) :: rho(nel)
    real(8), intent(out) :: p(nel)
    type(secret_cell_t) :: c
    type(grad_type) :: g
    type(secret_broken_tbp_t) :: bt
    type(primary_poly_t) :: poly
    character(len=32) :: msg
    integer :: i
    c%ncells = nel + secret_lic_ok
    poly%nv = 4
    call check_flags(1, .true., .false., i)
    call g%init(nel, 3)
    call g%zero()
    call g%free()
    call bt%init(nel, 3)
    call bt%zero()
    call bt%free()
    do i = 1, nel
      if (rho(i) < 0.0d0) then
        write(msg, '(I6)') i
        print *, 'negative rho at ', trim(msg)
        call console_warn_helper(i, rho(i))
      end if
      p(i) = rho(i) * 2.0d0
    end do
  end subroutine run_mesh_step

  subroutine run_file_io_step(nel, iunit, rho, p)
    integer, intent(in) :: nel, iunit
    real(8), intent(in) :: rho(nel)
    real(8), intent(out) :: p(nel)
    integer :: i
    do i = 1, nel
      write(iunit, *) i, rho(i)
      p(i) = rho(i) * 2.0d0
    end do
  end subroutine run_file_io_step
end module mod_downstream_user
"""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--fua-extract", required=True)
    ap.add_argument("--fua-analyze", required=True)
    ap.add_argument("--fua-opt", required=True)
    ap.add_argument("--flang-root", default=None)
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="fua_extract_resilience_") as td:
        tmp = Path(td)
        src_dir = tmp / "src"
        ext_dir = tmp / "extract"
        rep_dir = tmp / "report"
        src_dir.mkdir(parents=True)

        (src_dir / "mod_legacy_logical.f90").write_text(MOD_LEGACY_LOGICAL, encoding="utf-8")
        (src_dir / "license_guard.F90").write_text(LICENSE_GUARD, encoding="utf-8")
        (src_dir / "mod_real_index_grad.f90").write_text(MOD_REAL_INDEX_GRAD, encoding="utf-8")
        (src_dir / "mod_broken_tbp.f90").write_text(MOD_BROKEN_TBP, encoding="utf-8")
        (src_dir / "mod_dup_a.f90").write_text(MOD_DUP_A, encoding="utf-8")
        (src_dir / "mod_dup_b.f90").write_text(MOD_DUP_B, encoding="utf-8")
        (src_dir / "downstream_user.f90").write_text(DOWNSTREAM_USER, encoding="utf-8")

        orig_logical = (src_dir / "mod_legacy_logical.f90").read_text(encoding="utf-8")
        orig_license = (src_dir / "license_guard.F90").read_text(encoding="utf-8")
        orig_grad = (src_dir / "mod_real_index_grad.f90").read_text(encoding="utf-8")

        ext_cmd = [
            sys.executable,
            args.fua_extract,
            "scan",
            str(src_dir),
            "--out-dir",
            str(ext_dir),
            "--project-name",
            "ResilienceSecretProj",
            "--fua-opt",
            args.fua_opt,
            "-j",
            "4",
        ]
        if args.flang_root:
            ext_cmd += ["--flang-root", args.flang_root]

        p_ext = subprocess.run(ext_cmd, capture_output=True, text=True)
        assert_true(
            p_ext.returncode == 0,
            f"fua-extract exited 0 (got {p_ext.returncode})\nSTDOUT:\n{p_ext.stdout}\nSTDERR:\n{p_ext.stderr}",
        )

        # Verify source files were never mutated in place
        assert_true(
            (src_dir / "mod_legacy_logical.f90").read_text(encoding="utf-8") == orig_logical,
            "mod_legacy_logical.f90 left untouched on disk",
        )
        assert_true(
            (src_dir / "license_guard.F90").read_text(encoding="utf-8") == orig_license,
            "license_guard.F90 left untouched on disk",
        )
        assert_true(
            (src_dir / "mod_real_index_grad.f90").read_text(encoding="utf-8") == orig_grad,
            "mod_real_index_grad.f90 left untouched on disk",
        )

        # Verify duplicate module warning with --exclude hint
        assert_true(
            "duplicate module definitions detected" in p_ext.stderr and "--exclude" in p_ext.stderr,
            "duplicate module warning includes --exclude guidance",
        )

        # Verify real local error printed for mod_broken_tbp.f90 (not redacted <ID>)
        assert_true(
            "FAILED mod_broken_tbp.f90: L18: No explicit type declared for 'unknown_secret_var'"
            in p_ext.stderr,
            "local stderr shows real line number and symbol name for failed unit",
        )

        manifest = json.loads((ext_dir / "project.fua.json").read_text(encoding="utf-8"))
        by_rel = {u["rel_path"]: u for u in manifest["units"]}

        assert_true(
            by_rel["mod_legacy_logical.f90"]["status"] == "ok"
            and "logical_eqv" in by_rel["mod_legacy_logical.f90"]["compat_fixups"],
            "mod_legacy_logical.f90 recovered via logical_eqv lenient retry",
        )
        assert_true(
            by_rel["license_guard.F90"]["status"] == "ok"
            and "ignore_cpp_error" in by_rel["license_guard.F90"]["compat_fixups"]
            and "ignore_short_date_and_time" in by_rel["license_guard.F90"]["compat_fixups"],
            "license_guard.F90 recovered via ignore_cpp_error + ignore_short_date_and_time",
        )
        assert_true(
            by_rel["mod_real_index_grad.f90"]["status"] == "ok"
            and "real_to_int" in by_rel["mod_real_index_grad.f90"]["compat_fixups"],
            "mod_real_index_grad.f90 recovered via real_to_int lenient retry",
        )
        assert_true(
            by_rel["mod_broken_tbp.f90"]["status"] == "failed",
            "mod_broken_tbp.f90 recorded as failed",
        )
        err_log = Path(by_rel["mod_broken_tbp.f90"]["log_path"])
        assert_true(
            err_log.is_file() and "unknown_secret_var" in err_log.read_text(encoding="utf-8"),
            "per-unit raw Flang stderr log saved under extract/logs/",
        )
        assert_true(
            all("unknown_secret_var" not in s for s in by_rel["mod_broken_tbp.f90"]["sanitized_errors"]),
            "sanitized_errors in manifest contains no raw identifiers",
        )
        assert_true(
            by_rel["downstream_user.f90"]["status"] == "ok",
            "downstream_user.f90 succeeded calling %init/%zero/%free on both lenient-recovered and TBP-stubbed types",
        )
        assert_true(
            manifest["stats"]["succeeded"] == 6
            and manifest["stats"]["failed"] == 1
            and manifest["stats"]["lenient_fixed"] == 3,
            f"manifest stats match expected counts (got {manifest['stats']})",
        )

        # Verify fua-analyze runs cleanly and maintains strict zero-leak redaction
        ana_cmd = [
            args.fua_analyze,
            "--manifest",
            str(ext_dir / "project.fua.json"),
            "--out-dir",
            str(rep_dir),
            "--emit-reports",
            "--emit-op2map",
            "--emit-umesh",
            "--emit-llm-diagnostics",
            "--verify-redaction",
        ]
        p_ana = subprocess.run(ana_cmd, capture_output=True, text=True)
        assert_true(
            p_ana.returncode == 0,
            f"fua-analyze --verify-redaction passed\nSTDOUT:\n{p_ana.stdout}\nSTDERR:\n{p_ana.stderr}",
        )

        cmap = json.loads((rep_dir / "codebase_map.json").read_text(encoding="utf-8"))
        mesh_loops = [lp for lp in cmap["loops"] if "run_mesh_step" in lp["enclosing_func"].lower()]
        file_loops = [lp for lp in cmap["loops"] if "run_file_io_step" in lp["enclosing_func"].lower()]
        assert_true(
            len(mesh_loops) == 1
            and mesh_loops[0]["classification"] == "op2_conformant"
            and any(iss["code"] == "W_CONSOLE_IO_IN_LOOP" for iss in mesh_loops[0]["issues"])
            and not any(iss["code"] == "E_IO_IN_LOOP" for iss in mesh_loops[0]["issues"]),
            "console print/write(*) + internal write + console helper keeps loop op2_conformant with W_CONSOLE_IO_IN_LOOP",
        )
        assert_true(
            len(file_loops) == 1
            and file_loops[0]["classification"] == "non_op2"
            and any(iss["code"] == "E_IO_IN_LOOP" for iss in file_loops[0]["issues"]),
            "external file write(iunit, *) still classified non_op2 with E_IO_IN_LOOP",
        )

        # Verify --strict-console-io demotes console print loop to non_op2 (E_IO_IN_LOOP)
        strict_rep_dir = tmp / "report_strict"
        p_strict = subprocess.run(
            [
                args.fua_analyze,
                "--manifest",
                str(ext_dir / "project.fua.json"),
                "--out-dir",
                str(strict_rep_dir),
                "--emit-reports",
                "--strict-console-io",
            ],
            capture_output=True,
            text=True,
        )
        assert_true(p_strict.returncode == 0, "fua-analyze --strict-console-io exited 0")
        strict_cmap = json.loads((strict_rep_dir / "codebase_map.json").read_text(encoding="utf-8"))
        strict_mesh = [lp for lp in strict_cmap["loops"] if "run_mesh_step" in lp["enclosing_func"].lower()]
        assert_true(
            len(strict_mesh) == 1
            and strict_mesh[0]["classification"] == "non_op2"
            and any(iss["code"] == "E_IO_IN_LOOP" for iss in strict_mesh[0]["issues"]),
            "--strict-console-io demotes console print loop to non_op2 (E_IO_IN_LOOP)",
        )

        bundle = (rep_dir / "redacted_diagnostics" / "llm_diagnostics_bundle.md").read_text(
            encoding="utf-8"
        )
        for forbidden in (
            "ResilienceSecretProj",
            "secret_cell_t",
            "secret_broken_tbp_t",
            "VENDOR_SECRET_KEY",
            "unknown_secret_var",
            "mod_broken_tbp",
            "primary_poly_t",
            "secondary_poly_t",
            "initializegrad_type",
        ):
            assert_true(forbidden not in bundle, f"zero-leak bundle check: '{forbidden}' absent")

        # Verify --debug mode & >64 KB Flang stderr pipe-deadlock regression!
        # Previously, >64 KB of Flang stderr filled the OS stderr PIPE while Python
        # waited on fua-opt.communicate(), causing a permanent 3-way deadlock.
        flood_src_dir = tmp / "flood_src"
        flood_ext_dir = tmp / "flood_extract"
        flood_src_dir.mkdir(parents=True)
        flood_lines = ["subroutine many_errors()", "  implicit none"]
        for k in range(700):
            flood_lines.append(f"  missing_sym_{k:04d} = {k}")
        flood_lines.append("end subroutine many_errors\n")
        (flood_src_dir / "stderr_flood.f90").write_text("\n".join(flood_lines), encoding="utf-8")
        (flood_src_dir / "tiny_ok.f90").write_text(
            "subroutine tiny_ok(n, a)\n  integer :: n, i\n  real(8) :: a(n)\n"
            "  do i = 1, n\n    a(i) = 1.0d0\n  end do\nend subroutine\n",
            encoding="utf-8",
        )
        flood_cmd = [
            sys.executable,
            args.fua_extract,
            "scan",
            str(flood_src_dir),
            "--out-dir",
            str(flood_ext_dir),
            "--fua-opt",
            args.fua_opt,
            "--debug",
            "--timeout",
            "30",
            "-j",
            "2",
        ]
        if args.flang_root:
            flood_cmd += ["--flang-root", args.flang_root]
        p_flood = subprocess.run(flood_cmd, capture_output=True, text=True, timeout=30)
        assert_true(
            p_flood.returncode == 0,
            f"stderr-flood (>64 KB) + --debug scan completed without pipe deadlock (rc={p_flood.returncode})",
        )
        flood_log = flood_ext_dir / "logs" / "stderr_flood.f90.err.log"
        assert_true(
            flood_log.is_file() and flood_log.stat().st_size > 65536,
            f"captured >64 KB Flang stderr without deadlock (got {flood_log.stat().st_size if flood_log.is_file() else 0} bytes)",
        )
        assert_true(
            "[fua-extract DEBUG] exec:" in p_flood.stderr
            and "Level 1/" in p_flood.stdout
            and "tiny_ok.f90" in p_flood.stdout,
            "--debug prints flang/fua-opt command lines and live per-unit progress",
        )

        # Verify automatic in-tree #include directory discovery (without passing -I),
        # transitive USE propagation from a .h header, nested #include, lowercase .f90
        # with #include, and curated mpif.h stub!
        inc_root = tmp / "inc_proj"
        inc_ext = tmp / "inc_extract"
        (inc_root / "src" / "include").mkdir(parents=True)
        (inc_root / "src" / "common").mkdir(parents=True)
        (inc_root / "src" / "jm51").mkdir(parents=True)
        (inc_root / "src" / "common" / "mod_solver_params.f90").write_text(
            "module mod_solver_params\n"
            "  implicit none\n"
            "  integer, parameter :: wp = 8\n"
            "end module mod_solver_params\n",
            encoding="utf-8",
        )
        (inc_root / "src" / "common" / "nested_vars.h").write_text(
            "  character(len=64) :: cfxyzfile\n",
            encoding="utf-8",
        )
        (inc_root / "src" / "include" / "solver_vars.h").write_text(
            "  use mod_solver_params, only: wp\n"
            "  implicit none\n"
            "  integer :: ncycle\n"
            "#include \"nested_vars.h\"\n",
            encoding="utf-8",
        )
        # Uppercase .F90 in a sibling subdirectory using #include without -I
        (inc_root / "src" / "jm51" / "steady_solver.F90").write_text(
            "subroutine steady_step(nel, rho, p)\n"
            "#include \"solver_vars.h\"\n"
            "  include 'mpif.h'\n"
            "  integer, intent(in) :: nel\n"
            "  real(wp), intent(in) :: rho(nel)\n"
            "  real(wp), intent(out) :: p(nel)\n"
            "  integer :: i, comm\n"
            "  ncycle = 1\n"
            "  cfxyzfile = 'mesh.xyz'\n"
            "  comm = MPI_COMM_WORLD\n"
            "  do i = 1, nel\n"
            "    p(i) = rho(i) * real(ncycle + comm, wp)\n"
            "  end do\n"
            "end subroutine steady_step\n",
            encoding="utf-8",
        )
        # Lowercase .f90 using #include (auto-detects -cpp without needing --cpp!)
        (inc_root / "src" / "jm51" / "lower_cpp.f90").write_text(
            "subroutine lower_cpp_sub()\n"
            "#include \"solver_vars.h\"\n"
            "  ncycle = 2\n"
            "  cfxyzfile = 'out.xyz'\n"
            "end subroutine lower_cpp_sub\n",
            encoding="utf-8",
        )
        inc_cmd = [
            sys.executable,
            args.fua_extract,
            "scan",
            str(inc_root),
            "--out-dir",
            str(inc_ext),
            "--fua-opt",
            args.fua_opt,
            "-j",
            "2",
        ]
        if args.flang_root:
            inc_cmd += ["--flang-root", args.flang_root]
        p_inc = subprocess.run(inc_cmd, capture_output=True, text=True, timeout=30)
        assert_true(
            p_inc.returncode == 0,
            f"multi-dir #include auto-discovery scan succeeded (rc={p_inc.returncode})\nSTDOUT:\n{p_inc.stdout}\nSTDERR:\n{p_inc.stderr}",
        )
        inc_manifest = json.loads((inc_ext / "project.fua.json").read_text(encoding="utf-8"))
        assert_true(
            inc_manifest["stats"]["succeeded"] == 3 and inc_manifest["stats"]["failed"] == 0,
            f"all 3 units (including nested #include, transitive USE in .h, lowercase .f90 #include, mpif.h) compiled cleanly (got {inc_manifest['stats']})",
        )
        assert_true(
            "Auto-discovered" in p_inc.stdout
            and not (inc_ext / "stubs" / "solver_vars.h").exists()
            and not (inc_ext / "stubs" / "nested_vars.h").exists(),
            "real in-tree headers were used (no empty stubs generated for them)",
        )

        # Verify deeply nested `if / else if / ...` chains (600 nested fir.if regions)
        # do not overflow the stack in fua-analyze (iterative walker + iterative handleIfOp).
        deep_src = tmp / "deep_src"
        deep_ext = tmp / "deep_extract"
        deep_rep = tmp / "deep_report"
        deep_src.mkdir(parents=True)
        deep_lines = [
            "subroutine deep_bc_dispatch(nel, bc_id, phi)",
            "  implicit none",
            "  integer, intent(in) :: nel, bc_id(nel)",
            "  real(8), intent(inout) :: phi(nel)",
            "  integer :: i",
            "  do i = 1, nel",
            "    if (bc_id(i) == 1) then",
            "      phi(i) = 1.0d0",
        ]
        for k in range(2, 601):
            deep_lines.append(f"    else if (bc_id(i) == {k}) then")
            deep_lines.append(f"      phi(i) = {k}.0d0")
        deep_lines += [
            "    else",
            "      phi(i) = 0.0d0",
            "    end if",
            "  end do",
            "end subroutine deep_bc_dispatch",
            "",
        ]
        (deep_src / "deep_bc.f90").write_text("\n".join(deep_lines), encoding="utf-8")
        deep_ext_cmd = [
            sys.executable,
            args.fua_extract,
            "scan",
            str(deep_src),
            "--out-dir",
            str(deep_ext),
            "--fua-opt",
            args.fua_opt,
        ]
        if args.flang_root:
            deep_ext_cmd += ["--flang-root", args.flang_root]
        p_dext = subprocess.run(deep_ext_cmd, capture_output=True, text=True, timeout=60)
        assert_true(
            p_dext.returncode == 0,
            f"deep 600-branch else-if extracted cleanly (rc={p_dext.returncode})",
        )
        p_dana = subprocess.run(
            [
                args.fua_analyze,
                "--manifest",
                str(deep_ext / "project.fua.json"),
                "--out-dir",
                str(deep_rep),
                "-v",
                "--emit-reports",
                "--emit-op2map",
                "--emit-umesh",
                "--emit-llm-diagnostics",
                "--verify-redaction",
            ],
            capture_output=True,
            text=True,
            timeout=60,
        )
        assert_true(
            p_dana.returncode == 0 and "[fua-analyze " in p_dana.stderr,
            f"fua-analyze handled 600-deep nested fir.if without stack overflow (rc={p_dana.returncode})\nSTDERR:\n{p_dana.stderr}",
        )
        deep_map = json.loads((deep_rep / "codebase_map.json").read_text(encoding="utf-8"))
        assert_true(
            len(deep_map["loops"]) == 1
            and deep_map["loops"][0]["classification"] == "op2_conformant",
            "600-branch else-if mesh loop classified op2_conformant",
        )

        # Verify crash-resilience edge cases (scalar assignment cycles, self-recursive
        # derived types in anonymized reproducers, INTEGER(16) wide constants,
        # exponential SymbolicExpr DAG chains, and string-trim else-if chains).
        edge_src = tmp / "edge_src"
        edge_ext = tmp / "edge_extract"
        edge_rep = tmp / "edge_report"
        edge_src.mkdir(parents=True)
        (edge_src / "crash_edge_cases.f90").write_text(
            "\n".join(
                [
                    "module mod_secret_edges",
                    "  implicit none",
                    "  type :: secret_grid_t",
                    "    integer :: ncell",
                    "    real(8), allocatable :: x(:)",
                    "    type(secret_grid_t), pointer :: coarse => null()",
                    "  end type secret_grid_t",
                    "contains",
                    "  subroutine scalar_cycle_caller(n)",
                    "    integer, intent(in) :: n",
                    "    integer :: a, b",
                    "    a = b",
                    "    b = a",
                    "    call scalar_cycle_callee(a)",
                    "  end subroutine scalar_cycle_caller",
                    "  subroutine scalar_cycle_callee(k)",
                    "    integer, intent(in) :: k",
                    "    if (k > 0) print *, k",
                    "  end subroutine scalar_cycle_callee",
                    "  subroutine recursive_type_and_i128(g, n)",
                    "    type(secret_grid_t), intent(inout) :: g",
                    "    integer, intent(in) :: n",
                    "    integer(16) :: bigi",
                    "    integer :: i",
                    "    bigi = 1234567890123456789_16 * 1000000000000_16",
                    "    do i = 1, n",
                    "      call secret_ext_helper(g%coarse, bigi)",
                    "      g%x(i) = g%coarse%x(i) + real(bigi, 8)",
                    "    end do",
                    "  end subroutine recursive_type_and_i128",
                    "  subroutine expr_dag_stress(a, b, key, n)",
                    "    integer, intent(in) :: a(:), n",
                    "    real(8), intent(inout) :: b(:)",
                    "    character(len=*), intent(in) :: key",
                    "    integer :: i, k",
                    "    do i = 1, n",
                    "      k = a(i)",
                ]
                + ["      k = k + k" for _ in range(30)]
                + [
                    "      if (trim(key) == 'opt0') then",
                    "        b(i) = real(k, 8)",
                ]
                + [
                    f"      else if (trim(key) == 'opt{j}') then\n        b(i) = {j}.0d0"
                    for j in range(1, 50)
                ]
                + [
                    "      end if",
                    "    end do",
                    "  end subroutine expr_dag_stress",
                    "end module mod_secret_edges",
                    "",
                ]
            ),
            encoding="utf-8",
        )
        edge_ext_cmd = [
            sys.executable,
            args.fua_extract,
            "scan",
            str(edge_src),
            "--out-dir",
            str(edge_ext),
            "--project-name",
            "SecretEdgeProj",
            "--fua-opt",
            args.fua_opt,
        ]
        if args.flang_root:
            edge_ext_cmd += ["--flang-root", args.flang_root]
        p_eext = subprocess.run(edge_ext_cmd, capture_output=True, text=True, timeout=60)
        assert_true(
            p_eext.returncode == 0,
            f"crash edge-case fixture extracted cleanly (rc={p_eext.returncode})\nSTDERR:\n{p_eext.stderr}",
        )
        p_eana = subprocess.run(
            [
                args.fua_analyze,
                "--manifest",
                str(edge_ext / "project.fua.json"),
                "--out-dir",
                str(edge_rep),
                "-v",
                "--emit-reports",
                "--emit-op2map",
                "--emit-umesh",
                "--emit-llm-diagnostics",
                "--verify-redaction",
            ],
            capture_output=True,
            text=True,
            timeout=30,
        )
        assert_true(
            p_eana.returncode == 0 and "audit=PASSED (0 leaks)" in p_eana.stdout,
            f"fua-analyze handled scalar cycle, self-recursive RecordType, i128, and DAG blowup cleanly with 0 leaks (rc={p_eana.returncode})\nSTDOUT:\n{p_eana.stdout}\nSTDERR:\n{p_eana.stderr}",
        )

    print("FUA-EXTRACT RESILIENCE TEST PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
