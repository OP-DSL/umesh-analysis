#!/usr/bin/env python3
"""Regression tests for fua-extract security hardening (pure Python, no Flang needed):

  1. INCLUDE names from scanned source can never make the stub generator write
     outside <out-dir>/stubs (path traversal / absolute paths).
  2. sanitize_flang_stderr() strips free text, paths, file names and identifier-shaped
     words before they reach the exported LLM diagnostic bundle.
  3. scan_declared_names() recovers identifiers of units Flang failed to compile.
  4. detect_bytecode_tool() never looks for fua-opt outside a recognised layout
     (e.g. <parent-of-checkout>/bin/fua-opt).
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

FAILURES = 0


def check(cond: bool, msg: str) -> None:
    global FAILURES
    if cond:
        print(f"  [PASS] {msg}")
    else:
        FAILURES += 1
        print(f"  [FAIL] {msg}")


def test_include_stubs(tmp: Path) -> None:
    from dep_graph import scan_source_file
    from stub_generator import generate_missing_include_stubs

    print("== INCLUDE stub containment")
    src = tmp / "proj" / "src"
    src.mkdir(parents=True)
    out = tmp / "work" / "extract_out"
    stub_dir = out / "stubs"
    # File at the location the pre-fix code would have overwritten via ../../
    sentinel = tmp / "work" / "keep.txt"
    sentinel.parent.mkdir(parents=True)
    sentinel.write_text("SENTINEL\n")
    abs_target = tmp / "abs_created.inc"

    existing_abs = tmp / "existing_sys.inc"
    existing_abs.write_text("! existing system include\n")

    includes = [
        "../../keep.txt",
        "../common/defs.inc",
        "sub/dir/local.inc",
        "a/../b.inc",
        str(abs_target),
        str(existing_abs),
        "../" * 40 + "deep.inc",
    ]
    body = "".join(f"  include '{inc}'\n" for inc in includes)
    (src / "unit.f90").write_text(f"subroutine s\n{body}end subroutine s\n")
    unit = scan_source_file(src / "unit.f90", src, set())
    check(unit.includes == includes, "scanner reports every INCLUDE verbatim")

    extra: list[Path] = []
    created = generate_missing_include_stubs([unit], [], stub_dir, extra_search_dirs=extra)
    base = stub_dir.resolve()

    check(sentinel.read_text() == "SENTINEL\n", "file outside stub dir is not overwritten")
    check(existing_abs.read_text() == "! existing system include\n", "existing absolute INCLUDE left untouched")
    check(not abs_target.exists(), "absolute INCLUDE path does not create a file")
    check(len(created) == 4, f"stubs created only for the 4 safe includes (got {len(created)})")
    for p in created:
        inside = True
        try:
            p.resolve().relative_to(base)
        except ValueError:
            inside = False
        check(inside, f"stub {p.relative_to(tmp)} lies inside stubs/")
    for d in extra:
        check(str(d.resolve()).startswith(str(base)), f"extra -I dir {d.relative_to(tmp)} inside stubs/")

    search = [base] + extra
    for inc in ("../../keep.txt", "../common/defs.inc", "sub/dir/local.inc", "a/../b.inc"):
        hit = any(os.path.isfile(os.path.join(str(d), inc)) for d in search)
        check(hit, f"'{inc}' resolves via OS filesystem lookup through the stub search dirs")
    leftovers = [p for p in tmp.rglob("*") if p.is_file()
                 and not str(p.resolve()).startswith(str(base))
                 and p.name not in ("keep.txt", "unit.f90", "existing_sys.inc")]
    check(not leftovers, "no files written anywhere else")


def test_sanitizer() -> None:
    from fua_extract import sanitize_flang_stderr

    print("== Flang stderr sanitization")
    stderr = "\n".join([
        "/proj/acme/solver.F90:12:2: error: #error ACME turbine licence missing for Contoso",
        "/proj/acme/solver.F90:13:2: warning: #warning CONTOSO_BUILD not set",
        "/proj/acme/solver.F90:40:3: error: Cannot open include file acme/private/turbine_params.inc",
        "C:\\work\\x.f90:3:1: error: Source file C:\\work\\acme\\secret_geom.inc was not found",
        "x.f90:5:7: error: No explicit type declared for 'rotor_hub_speed'",
        "x.f90:6:7: error: Reference to secret_kernel2 is ambiguous with hubgeom.f90",
        "x.f90:7:7: error: Must have INTEGER type, but is REAL(8)",
        "x.f90:8:7: error: Unterminated 'open quote with proprietary_name",
        "x.f90:9:7: error: LOGICAL operands must be compared using .EQV. or .NEQV.",
    ])
    out = sanitize_flang_stderr(stderr)
    joined = "\n".join(out)
    print("    " + "\n    ".join(out))
    for leak in ("ACME", "acme", "Contoso", "CONTOSO", "turbine", "licence", "secret",
                 "rotor", "hubgeom", "proprietary", "work", "C:"):
        check(leak not in joined, f"'{leak}' does not survive sanitization")
    check("error: #error directive <TEXT>" in out, "#error body replaced by fixed template")
    check("error: Must have INTEGER type, but is REAL(8)" in out, "generic message kept intact")
    check(
        "error: LOGICAL operands must be compared using .EQV. or .NEQV." in out,
        "Fortran operator message kept intact",
    )


def test_declared_names(tmp: Path) -> None:
    from dep_graph import scan_declared_names

    print("== Declared-name scan for failed units")
    f = tmp / "broken.F90"
    f.write_text(
        "module acme_turbine_mod\n"
        "  use iso_c_binding\n"
        "  implicit none\n"
        "  type, public :: rotor_state_t\n"
        "    real(8), allocatable :: blade_pitch(:), hub_speed\n"
        "  end type rotor_state_t\n"
        "  integer, parameter :: n_blades = 3, max_stage = &\n"
        "       12\n"
        "  common /turbine_blk/ ngears\n"
        "contains\n"
        "  pure elemental real(8) function rotor_torque(x)\n"
        "    real(8), intent(in) :: x\n"
        "    rotor_torque = x  ! syntax error below\n"
        "    rotor_torque = (\n"
        "  end function\n"
        "  subroutine spin_up(st)\n"
        "    type(rotor_state_t), intent(inout) :: st\n"
        "    procedure(spin_up), pointer :: cb => null()\n"
        "  end subroutine spin_up\n"
        "end module acme_turbine_mod\n"
    )
    names = set(scan_declared_names(f))
    for want in ("acme_turbine_mod", "rotor_state_t", "blade_pitch", "hub_speed",
                 "n_blades", "max_stage", "turbine_blk", "rotor_torque", "spin_up", "st", "cb"):
        check(want in names, f"declared name '{want}' recovered")


def test_bytecode_tool_lookup(tools_dir: Path, tmp: Path) -> None:
    print("== fua-opt lookup restricted to recognised layouts")
    probe = (
        "import sys, os; from pathlib import Path; sys.path.insert(0, sys.argv[1]);"
        "os.environ['PATH'] = '';"
        "import fua_extract as fe;"
        "r = fe.detect_bytecode_tool(Path(sys.argv[2]) / 'no-flang');"
        "print(r if r else 'NONE')"
    )

    def layout(script_dir: Path) -> str:
        script_dir.mkdir(parents=True)
        for name in ("fua_extract.py", "dep_graph.py", "stub_generator.py"):
            shutil.copy2(tools_dir / name, script_dir / name)
        res = subprocess.run(
            [sys.executable, "-I", "-c", probe, str(script_dir), str(tmp)],
            capture_output=True, text=True, check=True,
        )
        return res.stdout.strip()

    # Source checkout cloned directly into a shared dir: <shared>/umesh-analysis/...
    shared = tmp / "shared"
    repo = shared / "umesh-analysis"
    (shared / "bin").mkdir(parents=True)
    (shared / "bin" / "fua-opt").write_text("planted\n")
    got = layout(repo / "tools" / "fua-extract")
    check(got == "NONE", f"source checkout ignores <parent>/bin/fua-opt (got {got})")
    (repo / "CMakeLists.txt").write_text("# repo marker\n")
    (repo / "build" / "bin").mkdir(parents=True)
    (repo / "build" / "bin" / "fua-opt").write_text("in-tree\n")
    # Re-run now that the repo marker (CMakeLists.txt) and an in-tree build exist.
    shutil.rmtree(repo / "tools")
    got = layout(repo / "tools" / "fua-extract")
    check(
        got == str((repo / "build" / "bin" / "fua-opt").resolve()),
        f"source checkout uses <repo>/build/bin/fua-opt (got {got})",
    )

    # Installed layout: <prefix>/share/fua/fua-extract -> <prefix>/bin/fua-opt
    prefix = tmp / "prefix"
    (prefix / "bin").mkdir(parents=True)
    (prefix / "bin" / "fua-opt").write_text("installed\n")
    got = layout(prefix / "share" / "fua" / "fua-extract")
    check(
        got == str((prefix / "bin" / "fua-opt").resolve()),
        f"installed layout uses <prefix>/bin/fua-opt (got {got})",
    )


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--tools-dir", required=True, help="Path to tools/fua-extract")
    args = ap.parse_args()
    tools_dir = Path(args.tools_dir).resolve()
    sys.path.insert(0, str(tools_dir))

    with tempfile.TemporaryDirectory(prefix="fua_sec_") as td:
        tmp = Path(td).resolve()
        (tmp / "a").mkdir()
        (tmp / "b").mkdir()
        (tmp / "c").mkdir()
        test_include_stubs(tmp / "a")
        test_sanitizer()
        test_declared_names(tmp / "b")
        test_bytecode_tool_lookup(tools_dir, tmp / "c")

    if FAILURES:
        print(f"EXTRACT SECURITY TESTS FAILED: {FAILURES} check(s)")
        return 1
    print("All extract security checks passed.")
    return 0


if __name__ == "__main__":
    os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    raise SystemExit(main())
