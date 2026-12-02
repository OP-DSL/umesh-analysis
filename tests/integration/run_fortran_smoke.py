#!/usr/bin/env python3
"""End-to-end Fortran smoke test: fua-extract (real Flang) -> fua-analyze -> zero-leak audit."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def assert_true(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(f"SMOKE TEST FAILED: {msg}")
    print(f"  [PASS] {msg}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--fua-extract", required=True)
    ap.add_argument("--fua-analyze", required=True)
    ap.add_argument("--fua-opt", required=True)
    ap.add_argument("--fixture-dir", required=True)
    ap.add_argument("--flang-root", default=None)
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="fua_fortran_smoke_") as td:
        tmp = Path(td)
        ext_dir = tmp / "extract"
        rep_dir = tmp / "report"

        ext_cmd = [
            sys.executable,
            args.fua_extract,
            "scan",
            args.fixture_dir,
            "--out-dir",
            str(ext_dir),
            "--project-name",
            "ProprietarySmoke",
        ]
        if args.flang_root:
            ext_cmd += ["--flang-root", args.flang_root]

        p_ext = subprocess.run(ext_cmd, capture_output=True, text=True)
        if p_ext.returncode != 0:
            raise AssertionError(
                f"fua-extract failed ({p_ext.returncode}):\nSTDOUT:\n{p_ext.stdout}\nSTDERR:\n{p_ext.stderr}"
            )

        manifest = ext_dir / "project.fua.json"
        assert_true(manifest.is_file(), "fua-extract produced project.fua.json with auto-stubbed vendor module")

        ana_cmd = [
            args.fua_analyze,
            "--manifest",
            str(manifest),
            "--out-dir",
            str(rep_dir),
            "--emit-reports",
            "--emit-op2map",
            "--emit-umesh",
            "--emit-llm-diagnostics",
            "--verify-redaction",
        ]
        p_ana = subprocess.run(ana_cmd, capture_output=True, text=True)
        if p_ana.returncode != 0:
            raise AssertionError(
                f"fua-analyze failed ({p_ana.returncode}):\nSTDOUT:\n{p_ana.stdout}\nSTDERR:\n{p_ana.stderr}"
            )

        data = json.loads((rep_dir / "codebase_map.json").read_text(encoding="utf-8"))
        assert_true(data["summary"]["units_ok"] >= 1, f"Extracted units_ok >= 1 (got {data['summary']['units_ok']})")

        loops = data["loops"]
        by_fn = lambda sub: [lp for lp in loops if sub in lp["enclosing_func"].lower()]

        assert_true(
            any(lp["classification"] == "op2_conformant" for lp in by_fn("direct_kernel")),
            "proprietary_direct_kernel classified op2_conformant",
        )
        assert_true(
            any(
                lp["classification"] == "op2_conformant"
                and any(a["indirection_depth"] == 1 and a["mode"] == "inc" for a in lp["accesses"])
                for lp in by_fn("scatter_kernel")
            ),
            "proprietary_scatter_kernel classified op2_conformant indirect inc",
        )
        assert_true(
            any(
                lp["classification"] == "non_op2"
                and any(i["code"] == "E_DOUBLE_INDIRECTION" for i in lp["issues"])
                for lp in by_fn("double_indirection")
            ),
            "proprietary_double_indirection flagged non_op2 (E_DOUBLE_INDIRECTION)",
        )

        # Verify op2map MLIR & UMesh IR
        p_opt = subprocess.run([args.fua_opt, str(rep_dir / "codebase.op2map.mlir")], capture_output=True, text=True)
        assert_true(p_opt.returncode == 0, "fua-opt verified codebase.op2map.mlir")

        umesh_txt = (rep_dir / "raised_loops.umesh.mlir").read_text(encoding="utf-8")
        assert_true("umesh.iterate" in umesh_txt, "raised_loops.umesh.mlir emitted umesh.iterate")

        # Verify zero-leak redaction
        bundle = (rep_dir / "redacted_diagnostics" / "llm_diagnostics_bundle.md").read_text(encoding="utf-8")
        repros = sorted((rep_dir / "redacted_diagnostics" / "reproducers").glob("*.anon.mlir"))
        assert_true(len(repros) >= 1, f"Emitted >=1 anonymized reproducer (got {len(repros)})")
        for forbidden in ("proprietary_", "ProprietarySmoke", "nonexistent_vendor", "el_density", "el_pressure", "cell_to_node", "node_force", "mini_umesh"):
            assert_true(forbidden not in bundle, f"Zero-leak bundle check: '{forbidden}' absent")
            for rp in repros:
                assert_true(forbidden not in rp.read_text(encoding="utf-8"), f"Zero-leak {rp.name}: '{forbidden}' absent")
        for rp in repros:
            p_re = subprocess.run([args.fua_opt, "--fua-loop-analysis", str(rp)], capture_output=True, text=True)
            assert_true(p_re.returncode == 0, f"fua-opt verified & re-analyzed {rp.name}")

    print("FORTRAN END-TO-END SMOKE TEST PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
