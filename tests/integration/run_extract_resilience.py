#!/usr/bin/env python3
"""Integration test for fua-extract local diagnostics, lenient legacy retry,
spec-preserving fallback module stubs, duplicate module safety, and zero-leak redaction."""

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

MOD_BROKEN_GRAD = """\
module mod_broken_grad
  implicit none
  type :: secret_grad_t
    integer :: n = 0
    real(8), allocatable :: gx(:)
  contains
    procedure :: init => grad_init
  end type secret_grad_t
contains
  subroutine grad_init(this)
    class(secret_grad_t), intent(inout) :: this
    this%n = 1
  end subroutine grad_init

  subroutine grad_compute(a, n)
    integer, intent(in) :: n
    integer, intent(inout) :: a(n)
    real(4) :: bad_real_idx
    bad_real_idx = 1.0
    a(bad_real_idx) = 42
  end subroutine grad_compute
end module mod_broken_grad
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
  use mod_broken_grad, only: secret_grad_t, grad_compute
  use dup_poly_mod, only: primary_poly_t
  implicit none
contains
  subroutine run_mesh_step(nel, rho, p)
    integer, intent(in) :: nel
    real(8), intent(in) :: rho(nel)
    real(8), intent(out) :: p(nel)
    type(secret_cell_t) :: c
    type(secret_grad_t) :: g
    type(primary_poly_t) :: poly
    integer :: i, tmp(4)
    c%ncells = nel + secret_lic_ok
    g%n = nel
    poly%nv = 4
    call check_flags(1, .true., .false., i)
    call grad_compute(tmp, 4)
    do i = 1, nel
      p(i) = rho(i) * 2.0d0
    end do
  end subroutine run_mesh_step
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
        (src_dir / "mod_broken_grad.f90").write_text(MOD_BROKEN_GRAD, encoding="utf-8")
        (src_dir / "mod_dup_a.f90").write_text(MOD_DUP_A, encoding="utf-8")
        (src_dir / "mod_dup_b.f90").write_text(MOD_DUP_B, encoding="utf-8")
        (src_dir / "downstream_user.f90").write_text(DOWNSTREAM_USER, encoding="utf-8")

        orig_logical = (src_dir / "mod_legacy_logical.f90").read_text(encoding="utf-8")
        orig_license = (src_dir / "license_guard.F90").read_text(encoding="utf-8")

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

        # Verify duplicate module warning with --exclude hint
        assert_true(
            "duplicate module definitions detected" in p_ext.stderr and "--exclude" in p_ext.stderr,
            "duplicate module warning includes --exclude guidance",
        )

        # Verify real local error printed for mod_broken_grad.f90 (not redacted <ID>)
        assert_true(
            "FAILED mod_broken_grad.f90: L20: Must have INTEGER type, but is REAL(4)" in p_ext.stderr,
            "local stderr shows real line number and Flang error for failed unit",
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
            by_rel["mod_broken_grad.f90"]["status"] == "failed",
            "mod_broken_grad.f90 recorded as failed",
        )
        err_log = Path(by_rel["mod_broken_grad.f90"]["log_path"])
        assert_true(
            err_log.is_file() and "bad_real_idx" in err_log.read_text(encoding="utf-8"),
            "per-unit raw Flang stderr log saved under extract/logs/",
        )
        assert_true(
            all("bad_real_idx" not in s for s in by_rel["mod_broken_grad.f90"]["sanitized_errors"]),
            "sanitized_errors in manifest contains no raw identifiers",
        )
        assert_true(
            by_rel["downstream_user.f90"]["status"] == "ok",
            "downstream_user.f90 succeeded using spec-preserving fallback stub + primary duplicate module",
        )
        assert_true(
            manifest["stats"]["succeeded"] == 5 and manifest["stats"]["failed"] == 1
            and manifest["stats"]["lenient_fixed"] == 2,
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
            "--emit-llm-diagnostics",
            "--verify-redaction",
        ]
        p_ana = subprocess.run(ana_cmd, capture_output=True, text=True)
        assert_true(
            p_ana.returncode == 0,
            f"fua-analyze --verify-redaction passed\nSTDOUT:\n{p_ana.stdout}\nSTDERR:\n{p_ana.stderr}",
        )

        bundle = (rep_dir / "redacted_diagnostics" / "llm_diagnostics_bundle.md").read_text(
            encoding="utf-8"
        )
        for forbidden in (
            "ResilienceSecretProj",
            "secret_cell_t",
            "secret_grad_t",
            "VENDOR_SECRET_KEY",
            "bad_real_idx",
            "mod_broken_grad",
            "primary_poly_t",
            "secondary_poly_t",
        ):
            assert_true(forbidden not in bundle, f"zero-leak bundle check: '{forbidden}' absent")

    print("FUA-EXTRACT RESILIENCE TEST PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
