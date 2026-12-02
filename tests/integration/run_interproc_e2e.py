#!/usr/bin/env python3
"""End-to-end integration test for fua-analyze (interprocedural + redaction + umesh)."""

from __future__ import annotations

import argparse
import json
import subprocess
import tempfile
from pathlib import Path


def assert_true(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(f"TEST FAILED: {msg}")
    print(f"  [PASS] {msg}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--fua-analyze", required=True)
    ap.add_argument("--fua-opt", required=True)
    ap.add_argument("--input", required=True)
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="fua_e2e_") as td:
        out_dir = Path(td)
        cmd = [
            args.fua_analyze,
            "--input", args.input,
            "--out-dir", str(out_dir),
            "--emit-reports",
            "--emit-op2map",
            "--emit-umesh",
            "--emit-llm-diagnostics",
            "--verify-redaction",
        ]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            raise AssertionError(
                f"fua-analyze exited {proc.returncode}:\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
            )

        data = json.loads((out_dir / "codebase_map.json").read_text(encoding="utf-8"))
        loops = data["loops"]

        poly = [lp for lp in loops if "poly_eos" in lp["enclosing_func"]]
        poly_sets = {lp["iteration_set"] for lp in poly if lp["classification"] == "op2_conformant"}
        assert_true("set_nel" in poly_sets and "set_ncp" in poly_sets,
                    f"Polymorphic kernel specialized on both set_nel and set_ncp (got {poly_sets})")

        has_indirect_tbl = any(
            a["indirection_depth"] == 1 and "secret_mat_table" in a["target"]
            for lp in poly for a in lp["accesses"]
        )
        assert_true(has_indirect_tbl, "Interprocedural callee summary discovered hidden indirect read of secret_mat_table")

        drv = [lp for lp in loops if "secret_driver" in lp["enclosing_func"]]
        assert_true(
            any(lp["classification"] == "non_op2" and any(i["code"] == "E_DOUBLE_INDIRECTION" for i in lp["issues"])
                for lp in drv),
            "Driver double-indirection loop flagged non_op2 (E_DOUBLE_INDIRECTION)",
        )

        # Verify op2map MLIR round-trip via fua-opt
        p_opt = subprocess.run([args.fua_opt, str(out_dir / "codebase.op2map.mlir")], capture_output=True, text=True)
        assert_true(p_opt.returncode == 0, "fua-opt verified codebase.op2map.mlir")

        # Verify UMesh MLIR raised the polymorphic conformant loops (including indirect access via callee)
        umesh_txt = (out_dir / "raised_loops.umesh.mlir").read_text(encoding="utf-8")
        assert_true("umesh.iterate" in umesh_txt, "raised_loops.umesh.mlir emitted umesh.iterate operations")
        assert_true("umesh.indirect_access" in umesh_txt, "raised_loops.umesh.mlir emitted umesh.indirect_access from callee summary")

        # Verify zero-leak redaction across bundle & reproducers
        bundle_txt = (out_dir / "redacted_diagnostics" / "llm_diagnostics_bundle.md").read_text(encoding="utf-8")
        repros = list((out_dir / "redacted_diagnostics" / "reproducers").glob("*.anon.mlir"))
        assert_true(len(repros) >= 1, f"Emitted >=1 anonymized reproducer (got {len(repros)})")
        for forbidden in ("secret_", "elmat", "elpres", "cpmat", "cppres", "poly_eos", "eval_eos"):
            assert_true(forbidden not in bundle_txt, f"Bundle zero-leak check: '{forbidden}' absent")
            for rp in repros:
                rtxt = rp.read_text(encoding="utf-8")
                assert_true(forbidden not in rtxt, f"{rp.name} zero-leak check: '{forbidden}' absent")
        for rp in repros:
            pr = subprocess.run([args.fua_opt, "--fua-loop-analysis", str(rp)], capture_output=True, text=True)
            assert_true(pr.returncode == 0, f"fua-opt verified & re-analyzed {rp.name}")

    print("INTERPROCEDURAL END-TO-END TEST PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
