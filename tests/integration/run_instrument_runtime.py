#!/usr/bin/env python3
"""End-to-end compile-and-run test for fua-instrument + libfua_rt + runtime fusion.

Tests the complete workflow:
  1. fua-extract scan -> fua-analyze (static codebase_map.json)
  2. fua-instrument (FULL copy of source tree + staged fua_rt/)
  3. Native build of libfua_rt.a + instrumented Fortran app (and -i8 check when gfortran present)
  4. Execute binary -> verify fua_runtime_rank0.json written cleanly on exit
  5. fua-analyze --runtime-profile ... --exercised-only --verify-redaction
  6. Verify exercised/dead loops, pointer/slice alias groups, set equivalences,
     one-shot map probes (incl. permutation), and 0 redaction leaks.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def assert_true(cond: bool, msg: str) -> None:
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        sys.exit(1)
    print(f"  OK: {msg}")


MESH_CFG_H = """\
! Shared include header preserved in full staged copy
integer, parameter :: FUA_TEST_STEPS = 4
"""

MESH_DATA_F90 = """\
module secret_mesh_data
  implicit none

  ! Derived type with BOTH a type-bound procedure and a FINAL subroutine
  ! (Fortran C711 / Intel error #8894 forbids passing this to `type(*)`!).
  type :: poly_item_t
    real(8) :: area = 0.0d0
  contains
    procedure :: bump_area => poly_bump_area
    final :: poly_finalize
  end type poly_item_t

  type :: poly_holder_t
    type(poly_item_t), allocatable :: polygons(:)
  contains
    procedure :: update_polygons => holder_update_polygons
  end type poly_holder_t

  ! Array of derived types containing an allocatable array component
  ! (Fortran C618 / Intel #6159 forbids standalone `sendbuf%buf`!).
  type :: comm_buf_t
    integer, allocatable :: buf(:)
  end type comm_buf_t

  integer :: n_nodes, n_cells, n_edges
  type(comm_buf_t), allocatable :: sendbuf(:)
  real(8), allocatable, target :: node_x(:)
  real(8), allocatable, target :: cell_vol(:)
  real(8), allocatable :: cell_out(:)
  real(8), allocatable :: edge_flux(:)
  real(8), allocatable :: unused_visc(:)
  real(8), allocatable, target :: work_pool(:)
  real(8), pointer :: p_vol(:) => null()
  integer, allocatable :: edge_nodes(:,:)
  integer, allocatable :: cell_perm(:)

contains

  subroutine poly_bump_area(self, delta)
    class(poly_item_t), intent(inout) :: self
    real(8), intent(in) :: delta
    self%area = self%area + delta
  end subroutine poly_bump_area

  subroutine poly_finalize(self)
    type(poly_item_t), intent(inout) :: self
    self%area = 0.0d0
  end subroutine poly_finalize

  subroutine holder_update_polygons(this, n_c)
    class(poly_holder_t), intent(inout) :: this
    integer, intent(in) :: n_c
    integer :: i
    do i = 1, n_c
      call this%polygons(i)%bump_area(cell_vol(i))
    end do
  end subroutine holder_update_polygons

end module secret_mesh_data
"""

KERNELS_F90 = """\
module secret_kernels
  implicit none
contains

  pure subroutine pure_scale(n, arr)
    integer, intent(in) :: n
    real(8), intent(inout) :: arr(n)
    integer :: i
    do i = 1, n
      arr(i) = arr(i) * 1.0d0
    end do
  end subroutine pure_scale

  subroutine edge_flux_kernel(n_e, e2n, x, flux)
#include "mesh_cfg.h"
    integer, intent(in) :: n_e
    integer, intent(in) :: e2n(2, n_e)
    real(8), intent(in) :: x(:)
    real(8), intent(inout) :: flux(n_e)
    integer :: i, n1, n2
    !$omp parallel do default(shared) private(i, n1, n2)
    do i = 1, n_e
      n1 = e2n(1, i)
      n2 = e2n(2, i)
      flux(i) = flux(i) + (x(n2) - x(n1)) * real(FUA_TEST_STEPS, 8)
    end do
    !$omp end parallel do
  end subroutine edge_flux_kernel

  subroutine cell_vol_direct(n_c, vol_in, vol_out)
    integer, intent(in) :: n_c
    real(8), intent(in) :: vol_in(n_c)
    real(8), intent(inout) :: vol_out(n_c)
    ! Intentionally shadow Fortran intrinsics `loc`, `shape`, and `int`!
    real(8) :: loc(4), shape(4)
    integer :: int(4)
    integer :: i
    loc = 0.0d0
    shape = 0.0d0
    int = 0
    do i = 1, n_c
      vol_out(i) = vol_in(i) + 1.0d0 + loc(1) + shape(1) + real(int(1), 8)
    end do
  end subroutine cell_vol_direct

  subroutine assumed_size_kernel(n_c, arr_raw, out_arr)
    integer, intent(in) :: n_c
    real(8), intent(in) :: arr_raw(*)
    real(8), intent(inout) :: out_arr(n_c)
    real(8) :: loc(2)
    integer :: i
    loc = 0.0d0
    do i = 1, n_c
      out_arr(i) = out_arr(i) + arr_raw(i) * 0.5d0 + loc(1)
    end do
  end subroutine assumed_size_kernel

  subroutine work_pool_touch(n_w, wpool)
    integer, intent(in) :: n_w
    real(8), intent(inout) :: wpool(n_w)
    integer :: i
    do i = 1, n_w
      wpool(i) = wpool(i) + 0.1d0
    end do
  end subroutine work_pool_touch

  subroutine work_slice_kernel(n_c, w1, w2)
    integer, intent(in) :: n_c
    real(8), intent(inout) :: w1(n_c), w2(n_c)
    integer :: i
    do i = 1, n_c
      w2(i) = w1(i) * 2.0d0
    end do
  end subroutine work_slice_kernel

  subroutine perm_reorder_kernel(n_c, pmap, src_a, dst_a)
    integer, intent(in) :: n_c
    integer, intent(in) :: pmap(n_c)
    real(8), intent(in) :: src_a(n_c)
    real(8), intent(inout) :: dst_a(n_c)
    integer :: i, ic
    do i = 1, n_c
      ic = pmap(i)
      dst_a(ic) = src_a(i) + 1.0d0
    end do
  end subroutine perm_reorder_kernel

  subroutine comm_pack_kernel(p, n_c, perm, dst)
    use secret_mesh_data, only: sendbuf
    integer, intent(in) :: p, n_c
    integer, intent(in) :: perm(n_c)
    real(8), intent(inout) :: dst(n_c)
    integer :: i
    do i = 1, n_c
      dst(sendbuf(p)%buf(i)) = dst(perm(i)) + 0.25d0
    end do
  end subroutine comm_pack_kernel

  subroutine dead_unexercised_kernel(n_c, a)
    integer, intent(in) :: n_c
    real(8), intent(inout) :: a(n_c)
    integer :: i
    do i = 2, n_c
      a(i) = a(i - 1) + 1.0d0
    end do
  end subroutine dead_unexercised_kernel

end module secret_kernels
"""

MAIN_F90 = """\
program secret_cfd_driver
  use iso_fortran_env, only: output_unit
  use secret_mesh_data
  use secret_kernels
  implicit none
  integer :: i, step, env_len
  character(len=16) :: env_val
  type(poly_holder_t) :: holder

  n_nodes = 64
  n_cells = 100
  n_edges = 150

  allocate(node_x(n_nodes))
  allocate(cell_vol(n_cells), cell_out(n_cells))
  allocate(edge_flux(n_edges), edge_nodes(2, n_edges))
  allocate(work_pool(2 * n_cells))
  allocate(cell_perm(n_cells))
  allocate(holder%polygons(n_cells))
  allocate(sendbuf(2))
  allocate(sendbuf(1)%buf(n_cells), sendbuf(2)%buf(n_cells))

  do i = 1, n_nodes
    node_x(i) = real(i, 8)
  end do
  do i = 1, n_cells
    cell_vol(i) = real(i, 8) * 0.25d0
    cell_out(i) = 0.0d0
    cell_perm(i) = n_cells - i + 1
    sendbuf(1)%buf(i) = i
    sendbuf(2)%buf(i) = i
  end do
  do i = 1, n_edges
    edge_flux(i) = 0.0d0
    edge_nodes(1, i) = mod(i - 1, n_nodes) + 1
    edge_nodes(2, i) = mod(i, n_nodes) + 1
  end do
  work_pool = 1.0d0
  p_vol => cell_vol

  ! Direct loop over pointer-to-allocatable (must guard with associated, not allocated!)
  do i = 1, n_cells
    cell_out(i) = cell_out(i) + p_vol(i) * 0.0d0
  end do

  call pure_scale(n_cells, cell_vol)

  do step = 1, 3
    call edge_flux_kernel(n_edges, edge_nodes, node_x, edge_flux)
    call cell_vol_direct(n_cells, p_vol, cell_out)
    call assumed_size_kernel(n_cells, cell_vol, cell_out)
    call work_pool_touch(2 * n_cells, work_pool)
    call work_slice_kernel(n_cells, work_pool(1:n_cells), work_pool(n_cells+1:2*n_cells))
    call perm_reorder_kernel(n_cells, cell_perm, cell_vol, cell_out)
    call holder%update_polygons(n_cells)
    call comm_pack_kernel(1, n_cells, cell_perm, cell_out)
  end do

  env_val = ''
  env_len = 0
  call get_environment_variable('FUA_TEST_WAIT_SIGNAL', env_val, env_len)
  if (env_len > 0 .and. trim(env_val) == '1') then
    write(output_unit, '(A)') 'FUA_READY'
    flush(output_unit)
    do while (.true.)
      call edge_flux_kernel(n_edges, edge_nodes, node_x, edge_flux)
      call cell_vol_direct(n_cells, p_vol, cell_out)
    end do
  end if

  if (cell_out(1) < -1.0d99) then
    call dead_unexercised_kernel(n_cells, cell_out)
  end if
end program secret_cfd_driver
"""


def pick_native_compilers(flang_root: str | None) -> tuple[str, str, bool]:
    """Return (fc, cc, is_gfortran)."""
    gf = shutil.which("gfortran")
    gcc = shutil.which("gcc")
    if gf and gcc:
        return gf, gcc, True
    if flang_root:
        fl = Path(flang_root) / "bin" / "flang"
        cl = Path(flang_root) / "bin" / "clang"
        if fl.is_file() and cl.is_file():
            return str(fl), str(cl), False
        if fl.is_file() and gcc:
            return str(fl), gcc, False
    fc = shutil.which("flang") or shutil.which("ifx") or shutil.which("ifort")
    cc = shutil.which("clang") or shutil.which("cc")
    assert_true(bool(fc and cc), "native Fortran & C compilers available for compile-and-run test")
    return fc or "", cc or "", False


def compile_and_run_staged(
    staged_dir: Path,
    rt_out_dir: Path,
    fc: str,
    cc: str,
    extra_fflags: list[str] | None = None,
    use_preload: bool = False,
) -> Path:
    rt_dir = staged_dir / "fua_rt"
    env_build = os.environ.copy()
    env_build["FC"] = fc
    env_build["CC"] = cc
    # Note: build libfua_rt.a WITHOUT -fdefault-integer-8 even when user code uses -fdefault-integer-8
    # to explicitly prove cross-ABI -i8 safety!
    p_rt = subprocess.run(
        ["bash", str(rt_dir / "build_fua_rt.sh")],
        capture_output=True,
        text=True,
        env=env_build,
    )
    assert_true(
        p_rt.returncode == 0,
        f"build_fua_rt.sh succeeded with FC={fc} CC={cc}\nSTDOUT:\n{p_rt.stdout}\nSTDERR:\n{p_rt.stderr}",
    )

    # Verify fua_rt.h declares NULL (via <stddef.h>) for 0-arg fua_rt_table.c entries
    null_probe_c = rt_dir / "_fua_null_check.c"
    null_probe_o = rt_dir / "_fua_null_check.o"
    null_probe_c.write_text(
        '#include "fua_rt.h"\n'
        'const fua_rt_loop_meta_t fua_null_probe = {0, "", "", "", 1, 0, NULL, 0, 0};\n',
        encoding="utf-8",
    )
    p_null = subprocess.run(
        [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{rt_dir}", "-c", str(null_probe_c), "-o", str(null_probe_o)],
        capture_output=True,
        text=True,
    )
    null_probe_c.unlink(missing_ok=True)
    null_probe_o.unlink(missing_ok=True)
    assert_true(
        p_null.returncode == 0,
        f"fua_rt.h compiles strictly with NULL in -std=c11 -Werror\nSTDERR:\n{p_null.stderr}",
    )

    build_dir = staged_dir / ("build_i8" if extra_fflags else "build_std")
    build_dir.mkdir(parents=True, exist_ok=True)
    fflags = ["-O2", f"-I{rt_dir}", f"-I{staged_dir / 'include'}"] + (extra_fflags or [])

    objs = []
    for rel in ("src/mesh_data.F90", "src/kernels.F90", "src/main.F90"):
        obj = build_dir / (Path(rel).stem + ".o")
        cmd = [fc, *fflags, "-c", str(staged_dir / rel), "-o", str(obj)]
        p = subprocess.run(cmd, cwd=str(build_dir), capture_output=True, text=True)
        assert_true(
            p.returncode == 0,
            f"compiled instrumented {rel} (flags={extra_fflags or []})\nSTDERR:\n{p.stderr}",
        )
        objs.append(str(obj))

    exe = build_dir / "cfd_app"
    link_cmd = [fc, "-O2", *objs, str(rt_dir / "libfua_rt.a"), "-lpthread", "-o", str(exe)]
    p_link = subprocess.run(link_cmd, capture_output=True, text=True)
    assert_true(
        p_link.returncode == 0,
        f"linked instrumented executable\nSTDERR:\n{p_link.stderr}",
    )

    rt_out_dir.mkdir(parents=True, exist_ok=True)
    run_env = os.environ.copy()
    run_env["FUA_RT_OUT"] = str(rt_out_dir)
    if use_preload and (rt_dir / "libfua_rt_preload.so").is_file():
        run_env["LD_PRELOAD"] = str(rt_dir / "libfua_rt_preload.so")
    p_run = subprocess.run([str(exe)], capture_output=True, text=True, env=run_env, timeout=30)
    assert_true(
        p_run.returncode == 0,
        f"instrumented binary ran cleanly (rc={p_run.returncode})\nSTDERR:\n{p_run.stderr}",
    )
    prof_path = rt_out_dir / "fua_runtime_rank0.json"
    assert_true(prof_path.is_file(), f"runtime profile generated at {prof_path}")
    return prof_path


def test_signal_interruption(exe: Path, rt_sig_dir: Path) -> Path:
    """Verify SIGUSR1 live snapshot + SIGINT (Ctrl+C) async-signal-safe dump."""
    rt_sig_dir.mkdir(parents=True, exist_ok=True)
    prof_path = rt_sig_dir / "fua_runtime_rank0.json"
    run_env = os.environ.copy()
    run_env["FUA_RT_OUT"] = str(rt_sig_dir)
    run_env["FUA_TEST_WAIT_SIGNAL"] = "1"

    proc = subprocess.Popen(
        [str(exe)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        env=run_env,
    )
    try:
        assert proc.stdout is not None
        ready_line = proc.stdout.readline().strip()
        assert_true(ready_line == "FUA_READY", f"signal-test binary reached active loop (line={ready_line!r})")

        # 1. Live non-terminating snapshot via SIGUSR1 while actively looping
        proc.send_signal(signal.SIGUSR1)
        deadline = time.monotonic() + 5.0
        usr1_data = None
        while time.monotonic() < deadline:
            if prof_path.is_file():
                try:
                    usr1_data = json.loads(prof_path.read_text(encoding="utf-8"))
                    break
                except json.JSONDecodeError:
                    pass
            time.sleep(0.02)
        assert_true(usr1_data is not None, "SIGUSR1 wrote valid live JSON snapshot")
        assert_true(proc.poll() is None, "process kept running after SIGUSR1 snapshot")
        assert_true(
            usr1_data["interrupted_by_signal"] == 0 and usr1_data["exercised_loops"] >= 6,
            f"SIGUSR1 snapshot recorded >=6 exercised loops (got {usr1_data['exercised_loops']})",
        )
        usr1_edge_inv = max(
            (lp["invocations"] for lp in usr1_data["loops"] if "edge_flux_kernel" in lp["enclosing_func"]),
            default=0,
        )

        # Let the active loop run a bit more, then interrupt with Ctrl+C (SIGINT)
        time.sleep(0.08)
        proc.send_signal(signal.SIGINT)
        _, stderr_txt = proc.communicate(timeout=10)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    assert_true(
        proc.returncode == -signal.SIGINT,
        f"binary exited promptly with SIGINT status (-2, got {proc.returncode})\nSTDERR:\n{stderr_txt}",
    )
    assert_true(
        "Caught SIGUSR1" in stderr_txt and "Caught signal 2" in stderr_txt,
        f"runtime reported both SIGUSR1 snapshot and SIGINT dump\nSTDERR:\n{stderr_txt}",
    )
    sig_data = json.loads(prof_path.read_text(encoding="utf-8"))
    sig_edge_inv = max(
        (lp["invocations"] for lp in sig_data["loops"] if "edge_flux_kernel" in lp["enclosing_func"]),
        default=0,
    )
    assert_true(
        sig_data["interrupted_by_signal"] == int(signal.SIGINT)
        and sig_data["exercised_loops"] >= 6
        and sig_edge_inv >= usr1_edge_inv,
        f"SIGINT dump recorded interrupted_by_signal=2, >=6 loops, invocations {usr1_edge_inv} -> {sig_edge_inv}",
    )
    return prof_path


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--fua-extract", required=True)
    ap.add_argument("--fua-analyze", required=True)
    ap.add_argument("--fua-instrument", required=True)
    ap.add_argument("--fua-opt", required=True)
    ap.add_argument("--flang-root", default=None)
    args = ap.parse_args()

    fc, cc, is_gfortran = pick_native_compilers(args.flang_root)

    with tempfile.TemporaryDirectory(prefix="fua_inst_rt_") as td:
        tmp = Path(td)
        src_dir = tmp / "orig_src"
        ext_dir = tmp / "extract"
        rep_static = tmp / "report_static"
        staged_dir = tmp / "staged_src"
        rt_dir_out = tmp / "rt_out"
        rep_fused = tmp / "report_fused"

        (src_dir / "src").mkdir(parents=True)
        (src_dir / "include").mkdir(parents=True)
        (src_dir / "include" / "mesh_cfg.h").write_text(MESH_CFG_H, encoding="utf-8")
        (src_dir / "src" / "mesh_data.F90").write_text(MESH_DATA_F90, encoding="utf-8")
        (src_dir / "src" / "kernels.F90").write_text(KERNELS_F90, encoding="utf-8")
        (src_dir / "src" / "main.F90").write_text(MAIN_F90, encoding="utf-8")
        (src_dir / "Makefile").write_text("# dummy build file\nall:\n\t@true\n", encoding="utf-8")
        (src_dir / "README.txt").write_text("original non-fortran asset\n", encoding="utf-8")

        orig_kernels = (src_dir / "src" / "kernels.F90").read_text(encoding="utf-8")

        # 1. Static extract + analyze
        ext_cmd = [
            sys.executable,
            args.fua_extract,
            "scan",
            str(src_dir),
            "--out-dir",
            str(ext_dir),
            "--project-name",
            "SecretCfdRuntimeTest",
            "--fua-opt",
            args.fua_opt,
            "-j",
            "2",
        ]
        if args.flang_root:
            ext_cmd += ["--flang-root", args.flang_root]
        p_ext = subprocess.run(ext_cmd, capture_output=True, text=True, timeout=60)
        assert_true(
            p_ext.returncode == 0,
            f"fua-extract succeeded\nSTDERR:\n{p_ext.stderr}",
        )

        p_ana1 = subprocess.run(
            [
                args.fua_analyze,
                "--manifest",
                str(ext_dir / "project.fua.json"),
                "--out-dir",
                str(rep_static),
                "--emit-reports",
            ],
            capture_output=True,
            text=True,
            timeout=60,
        )
        assert_true(
            p_ana1.returncode == 0,
            f"static fua-analyze succeeded\nSTDERR:\n{p_ana1.stderr}",
        )

        # 2. Instrument into FULL staged copy inside a read-only parent dir
        #    (simulating Apptainer `--bind $STAGED_DIR:/work/staged` where
        #    rmdir('/work/staged') raises EROFS/EACCES!)
        ro_parent = tmp / "ro_work"
        staged_dir = ro_parent / "staged"
        staged_dir.mkdir(parents=True)
        stale_ro_dir = staged_dir / "stale_ro_sub"
        stale_ro_dir.mkdir()
        stale_ro_file = stale_ro_dir / "stale.txt"
        stale_ro_file.write_text("stale content\n", encoding="utf-8")
        os.chmod(stale_ro_file, 0o444)
        os.chmod(stale_ro_dir, 0o555)
        os.chmod(ro_parent, 0o555)
        try:
            p_inst_noforce = subprocess.run(
                [
                    sys.executable,
                    args.fua_instrument,
                    "--src",
                    str(src_dir),
                    "--map",
                    str(rep_static / "codebase_map.json"),
                    "--out-dir",
                    str(staged_dir),
                ],
                capture_output=True,
                text=True,
                timeout=30,
            )
            assert_true(
                p_inst_noforce.returncode != 0,
                "fua-instrument refuses non-empty --out-dir without --force",
            )

            p_inst = subprocess.run(
                [
                    sys.executable,
                    args.fua_instrument,
                    "--src",
                    str(src_dir),
                    "--map",
                    str(rep_static / "codebase_map.json"),
                    "--out-dir",
                    str(staged_dir),
                    "--force",
                ],
                capture_output=True,
                text=True,
                timeout=30,
            )
            assert_true(
                p_inst.returncode == 0,
                f"fua-instrument --force succeeded on bind-mount-style --out-dir\nSTDOUT:\n{p_inst.stdout}\nSTDERR:\n{p_inst.stderr}",
            )
            assert_true(
                not stale_ro_dir.exists(),
                "stale read-only subdir cleared inside --out-dir without removing --out-dir itself",
            )
        finally:
            os.chmod(ro_parent, 0o755)
        assert_true(
            (staged_dir / "Makefile").is_file()
            and (staged_dir / "README.txt").is_file()
            and (staged_dir / "include" / "mesh_cfg.h").is_file(),
            "full source tree copy preserved non-Fortran files and headers",
        )
        assert_true(
            (src_dir / "src" / "kernels.F90").read_text(encoding="utf-8") == orig_kernels,
            "original source tree left 100% untouched",
        )
        inst_manifest = json.loads(
            (staged_dir / "fua_instrument_manifest.json").read_text(encoding="utf-8")
        )
        assert_true(
            inst_manifest["stats"]["instrumented_loops"] >= 6,
            f"instrumented >= 6 loops (got {inst_manifest['stats']})",
        )
        assert_true(
            any(s.get("reason") == "pure_or_elemental_procedure" for s in inst_manifest["skipped"]),
            "pure_scale subroutine safely skipped",
        )
        mesh_data_inst = (staged_dir / "src" / "mesh_data.F90").read_text(encoding="utf-8")
        mesh_data_flat = " ".join(mesh_data_inst.replace("&\n", " ").split())
        assert_true(
            "call fua_rt_arg(" in mesh_data_flat and "this%polygons" in mesh_data_flat,
            f"OOP derived-type array with TBP+FINAL (this%polygons) instrumented cleanly via fua_rt_arg\nFILE:\n{mesh_data_inst}",
        )
        kernels_inst = (staged_dir / "src" / "kernels.F90").read_text(encoding="utf-8")
        fua_call_lines = [ln for ln in kernels_inst.splitlines() if "fua_rt_" in ln]
        assert_true(
            not any(tok in ln for ln in fua_call_lines for tok in ("loc(", "shape(", "int(")),
            f"zero loc()/shape()/int() calls emitted in instrumented user scope (immune to shadowed names)\nLINES:\n{fua_call_lines}",
        )
        assert_true(
            "sendbuf%buf" not in kernels_inst,
            "never emitted illegal array-of-struct component reference `sendbuf%buf` (Fortran C618 / #6159)",
        )
        main_inst = (staged_dir / "src" / "main.F90").read_text(encoding="utf-8")
        assert_true(
            "allocated(p_vol)" not in main_inst,
            "never emitted illegal `allocated(p_vol)` on pointer-to-allocatable `p_vol`",
        )

        # Also verify fua-instrument defends against legacy codebase_map.json
        # that still contained `sendbuf%buf` (array-of-struct) or both is_allocatable+is_pointer!
        legacy_map = json.loads((rep_static / "codebase_map.json").read_text(encoding="utf-8"))
        for lp in legacy_map.get("loops", []):
            if "comm_pack_kernel" in lp.get("enclosing_func", ""):
                lp.setdefault("accesses", []).append(
                    {
                        "target": "sendbuf%buf",
                        "target_key": "legacy:sendbuf%buf",
                        "local_expr": "sendbuf%buf",
                        "kind": "dat",
                        "elem_bytes": 4,
                        "rank": 1,
                        "is_integer": True,
                        "is_allocatable": True,
                        "is_pointer": False,
                        "is_optional": False,
                        "is_assumed_size": False,
                        "is_map": True,
                    }
                )
        legacy_map_path = tmp / "legacy_codebase_map.json"
        legacy_map_path.write_text(json.dumps(legacy_map), encoding="utf-8")
        legacy_staged = tmp / "legacy_staged"
        p_legacy = subprocess.run(
            [
                sys.executable,
                args.fua_instrument,
                "--src",
                str(src_dir),
                "--map",
                str(legacy_map_path),
                "--out-dir",
                str(legacy_staged),
            ],
            capture_output=True,
            text=True,
            timeout=30,
        )
        assert_true(
            p_legacy.returncode == 0
            and "sendbuf%buf" not in (legacy_staged / "src" / "kernels.F90").read_text(encoding="utf-8"),
            "fua-instrument suppresses legacy `sendbuf%buf` from older codebase_map.json via Fortran source scan",
        )

        # 3. Compile & run staged copy (default integer kind)
        prof_path = compile_and_run_staged(staged_dir, rt_dir_out, fc, cc, use_preload=True)

        # 3a. Verify SIGUSR1 live snapshot + Ctrl+C (SIGINT) interruption under active loop load!
        sig_prof_path = test_signal_interruption(
            staged_dir / "build_std" / "cfd_app",
            tmp / "rt_out_sigint",
        )

        # 3b. Also verify -fdefault-integer-8 (-i8) cross-ABI compatibility under gfortran!
        if is_gfortran:
            prof_i8 = compile_and_run_staged(
                staged_dir,
                tmp / "rt_out_i8",
                fc,
                cc,
                extra_fflags=["-fdefault-integer-8"],
                use_preload=False,
            )
            i8_json = json.loads(prof_i8.read_text(encoding="utf-8"))
            assert_true(
                i8_json["exercised_loops"] >= 6,
                f"-fdefault-integer-8 (-i8) build compiled and ran cleanly ({i8_json['exercised_loops']} loops)",
            )

        # 4. Fuse runtime profile back into fua-analyze (with --exercised-only + --verify-redaction!)
        p_ana2 = subprocess.run(
            [
                args.fua_analyze,
                "--manifest",
                str(ext_dir / "project.fua.json"),
                "--runtime-profile",
                str(prof_path),
                "--out-dir",
                str(rep_fused),
                "--emit-reports",
                "--emit-op2map",
                "--emit-umesh",
                "--exercised-only",
                "--emit-llm-diagnostics",
                "--verify-redaction",
            ],
            capture_output=True,
            text=True,
            timeout=60,
        )
        assert_true(
            p_ana2.returncode == 0 and "audit=PASSED (0 leaks)" in p_ana2.stdout,
            f"fused fua-analyze passed with 0 redaction leaks\nSTDOUT:\n{p_ana2.stdout}\nSTDERR:\n{p_ana2.stderr}",
        )

        fused = json.loads((rep_fused / "codebase_map.json").read_text(encoding="utf-8"))
        rt_sec = fused.get("runtime_profile")
        assert_true(rt_sec is not None, "runtime_profile section present in codebase_map.json")
        assert_true(
            rt_sec["exercised_loops"] >= 6 and rt_sec["unexercised_loops"] >= 1,
            f"exercised ({rt_sec['exercised_loops']}) and unexercised ({rt_sec['unexercised_loops']}) loops separated",
        )

        # Check specific exercised vs dead loops
        loops_by_fn = {}
        for lp in fused["loops"]:
            if "runtime" in lp:
                loops_by_fn.setdefault(lp["enclosing_func"], []).append(lp)

        dead_loops = loops_by_fn.get("secret_kernels::dead_unexercised_kernel", [])
        assert_true(
            bool(dead_loops) and all(not lp["runtime"]["exercised"] for lp in dead_loops),
            "dead_unexercised_kernel marked exercised=false",
        )
        edge_loops = loops_by_fn.get("secret_kernels::edge_flux_kernel", [])
        assert_true(
            bool(edge_loops)
            and edge_loops[0]["runtime"]["invocations"] == 3
            and edge_loops[0]["runtime"]["total_iters"] == 450,
            f"edge_flux_kernel recorded 3 calls x 150 iters = 450 (got {edge_loops[0]['runtime'] if edge_loops else None})",
        )

        # Check pointer alias group uniting cell_vol / p_vol / assumed-size arr_raw
        alias_groups = rt_sec.get("alias_groups", [])
        found_vol_alias = False
        found_work_slice = False
        for grp in alias_groups:
            exprs = {m["local_expr"].lower() for m in grp["members"]}
            if "vol_in" in exprs and "arr_raw" in exprs:
                found_vol_alias = True
            if any(m["relation"] == "slice_alias" and m["offset_bytes"] == 100 * 8 for m in grp["members"]):
                found_work_slice = True
        assert_true(
            found_vol_alias,
            f"runtime alias group unified p_vol (vol_in) with assumed-size arr_raw (groups={alias_groups})",
        )
        assert_true(
            found_work_slice,
            f"runtime interval alias group detected work_pool slice at +800B offset (groups={alias_groups})",
        )

        # Check runtime set equivalences contain 100 (cells) and 150 (edges)
        obs_size_sets = [eq["observed_sizes"] for eq in rt_sec.get("set_equivalences", [])]
        assert_true(
            [100] in obs_size_sets and [150] in obs_size_sets,
            f"runtime set equivalences captured cell size 100 and edge size 150 (got {obs_size_sets})",
        )

        # Check one-shot map probes (e2n 1..64 and pmap 1..100 permutation!)
        map_obs = rt_sec.get("map_observations", [])
        found_perm = any(
            mo["is_permutation"] and mo["min_val"] == 1 and mo["max_val"] == 100
            for mo in map_obs
        )
        found_e2n = any(
            mo["min_val"] == 1 and mo["max_val"] == 64 and not mo["has_negative"]
            for mo in map_obs
        )
        assert_true(found_perm, f"one-shot map probe confirmed cell_perm is 1..100 bijection (got {map_obs})")
        assert_true(found_e2n, f"one-shot map probe confirmed edge_nodes range 1..64 (got {map_obs})")

        md_text = (rep_fused / "codebase_map.md").read_text(encoding="utf-8")
        assert_true(
            "## 10. Runtime Execution Profile & Dynamic Equivalence" in md_text
            and "### 10.2 Runtime Array & Pointer Alias Equivalence Groups" in md_text
            and "### 10.5 Empirical Integer Map Probes" in md_text,
            "codebase_map.md rendered full Section 10 runtime profile tables",
        )

        # 5. Also fuse the Ctrl+C (SIGINT) partial profile into fua-analyze!
        rep_sig = tmp / "report_sigint"
        p_ana_sig = subprocess.run(
            [
                args.fua_analyze,
                "--manifest",
                str(ext_dir / "project.fua.json"),
                "--runtime-profile",
                str(sig_prof_path),
                "--out-dir",
                str(rep_sig),
                "--emit-reports",
                "--exercised-only",
                "--emit-llm-diagnostics",
                "--verify-redaction",
            ],
            capture_output=True,
            text=True,
            timeout=60,
        )
        assert_true(
            p_ana_sig.returncode == 0 and "audit=PASSED (0 leaks)" in p_ana_sig.stdout,
            f"fua-analyze fused SIGINT partial profile with 0 leaks\nSTDOUT:\n{p_ana_sig.stdout}\nSTDERR:\n{p_ana_sig.stderr}",
        )
        sig_fused = json.loads((rep_sig / "codebase_map.json").read_text(encoding="utf-8"))
        assert_true(
            sig_fused["runtime_profile"]["interrupted_by_signal"] == int(signal.SIGINT)
            and sig_fused["runtime_profile"]["exercised_loops"] >= 6,
            "codebase_map.json recorded interrupted_by_signal=2 from Ctrl+C run",
        )
        sig_md = (rep_sig / "codebase_map.md").read_text(encoding="utf-8")
        assert_true(
            "Interrupted by signal 2" in sig_md,
            "codebase_map.md noted partial snapshot interrupted by signal 2",
        )

    print("FUA-INSTRUMENT + RUNTIME FUSION E2E TEST PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
