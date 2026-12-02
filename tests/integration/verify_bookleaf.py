#!/usr/bin/env python3
"""End-to-end ground-truth verification of fua-analyze output on BookLeaf_F90."""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path


def assert_true(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(f"VERIFICATION FAILED: {msg}")
    print(f"  [PASS] {msg}")


def main() -> int:
    if len(sys.argv) < 2:
        sys.stderr.write("usage: verify_bookleaf.py <report_dir> [fua-opt] [umesh-opt]\n")
        return 2

    report_dir = Path(sys.argv[1])
    fua_opt = Path(sys.argv[2]) if len(sys.argv) >= 3 and sys.argv[2] else None
    umesh_opt = Path(sys.argv[3]) if len(sys.argv) >= 4 and sys.argv[3] else None

    json_path = report_dir / "codebase_map.json"
    md_path = report_dir / "codebase_map.md"
    dot_path = report_dir / "mesh_graph.dot"
    op2map_path = report_dir / "codebase.op2map.mlir"
    umesh_path = report_dir / "raised_loops.umesh.mlir"
    bundle_path = report_dir / "redacted_diagnostics" / "llm_diagnostics_bundle.md"
    repro_dir = report_dir / "redacted_diagnostics" / "reproducers"

    for p in (json_path, md_path, dot_path, op2map_path, umesh_path, bundle_path):
        assert_true(p.is_file() and p.stat().st_size > 0, f"Output exists and non-empty: {p.name}")

    data = json.loads(json_path.read_text(encoding="utf-8"))
    summary = data["summary"]

    # 1. Extraction & graceful failure isolation
    assert_true(summary["units_ok"] >= 120, f"Extracted >=120 valid BookLeaf units (got {summary['units_ok']})")
    failed_paths = [u["rel_path"] for u in data["failed_units"]]
    assert_true(
        any("hydro_kn_getclosure.f90" in p for p in failed_paths),
        "Broken WIP hydro_kn_getclosure.f90 gracefully isolated as E_FRONTEND_FLANG_ERROR",
    )

    # 2. C_LOC / C_F_POINTER handle table recovery
    assert_true(
        summary["handle_aliases_resolved"] >= 75,
        f"Resolved >=75 of 79 dh(id)%raddr/iaddr/zaddr handles via C_LOC/C_F_POINTER (got {summary['handle_aliases_resolved']})",
    )

    # 3. Sets & halo/subset discovery
    set_syms = {s["sym_name"] for s in data["sets"]}
    for expected in ("set_nel", "set_nel1", "set_nel2", "set_nnd", "set_nnd1", "set_nnd2", "set_ncp", "set_nmx", "set_nreg", "set_nmat"):
        assert_true(expected in set_syms, f"Discovered set {expected}")
    dyn_sets = {s["sym_name"] for s in data["sets"] if s["is_dynamic"]}
    assert_true("set_ncp" in dyn_sets and "set_nmx" in dyn_sets, "Identified dynamic multi-material sets (ncp, nmx)")

    # 4. Maps discovery (fixed arity, permutation, CSR, linked list)
    maps_by_name = {m["display_name"].lower(): m for m in data["maps"]}
    assert_true("ielnd" in maps_by_name and maps_by_name["ielnd"]["arity"] == 4 and maps_by_name["ielnd"]["kind"] == "fixed_arity",
                "Discovered ielnd (fixed arity 4)")
    assert_true("ielel" in maps_by_name and maps_by_name["ielel"]["arity"] == 4 and maps_by_name["ielel"]["kind"] == "fixed_arity",
                "Discovered ielel (fixed arity 4)")
    assert_true("ielreg" in maps_by_name and maps_by_name["ielreg"]["arity"] == 1,
                "Discovered ielreg (arity 1)")
    assert_true("ielsort1" in maps_by_name and maps_by_name["ielsort1"]["kind"] == "permutation",
                "Discovered ielsort1 (permutation)")
    assert_true("imxfcp" in maps_by_name and maps_by_name["imxfcp"]["kind"] == "csr_variable_arity",
                "Discovered imxfcp (csr_variable_arity)")
    assert_true("icpnext" in maps_by_name and maps_by_name["icpnext"]["kind"] == "linked_list",
                "Discovered icpnext (linked_list)")

    # 5. Dats & scratch conflict detection
    dats_by_name = {d["display_name"].lower(): d for d in data["dats"]}
    assert_true("elpressure" in dats_by_name and "eldensity" in dats_by_name and "ndx" in dats_by_name,
                "Resolved core mesh dats (elpressure, eldensity, ndx)")
    assert_true("rscratch22" in dats_by_name and dats_by_name["rscratch22"]["scratch_conflict"],
                "Detected cross-set scratch reuse conflict on rscratch22")

    # 6. Loop classifications (conformant, polymorphic dual-set, near-miss, non-OP2)
    loops = data["loops"]

    def find_loops(func_substr: str):
        return [lp for lp in loops if func_substr in lp["enclosing_func"].lower()]

    forcep = find_loops("hydro_kn_getforcep")
    forcep_sets = {lp["iteration_set"] for lp in forcep if lp["classification"] == "op2_conformant"}
    assert_true("set_nel" in forcep_sets and "set_ncp" in forcep_sets,
                f"Polymorphic hydro_kn_getforcep verified OP2-conformant in BOTH set_nel and set_ncp contexts (got {forcep_sets})")

    eos = find_loops("eos_kn_geteos")
    eos_sets = {lp["iteration_set"] for lp in eos if lp["classification"] == "op2_conformant"}
    assert_true("set_nel" in eos_sets and "set_ncp" in eos_sets,
                f"Polymorphic eos_kn_geteos verified OP2-conformant in BOTH set_nel and set_ncp contexts (got {eos_sets})")
    eos_indirect_param = any(
        a["indirection_depth"] == 1 and "eos_t" in a["target"].lower()
        for lp in eos for a in lp["accesses"]
    )
    assert_true(eos_indirect_param, "Interprocedurally discovered indirect read of eos_t%param/itype inside eos_kn_getpressure")

    cngather = find_loops("utils_kn_cngather")
    assert_true(
        any(lp["classification"] == "op2_conformant" and any(a["indirection_depth"] == 1 and "ielnd" in a["maps"] for a in lp["accesses"])
            for lp in cngather),
        "utils_kn_cngather classified OP2-conformant indirect READ via ielnd",
    )

    scatter = find_loops("hydro_kn_scatteracceleration")
    assert_true(
        any(lp["classification"] == "op2_near_miss" and any(i["code"] == "E_DOUBLE_INDIRECTION_PERMUTATION" for i in lp["issues"])
            for lp in scatter),
        "hydro_kn_scatteracceleration flagged op2_near_miss (E_DOUBLE_INDIRECTION_PERMUTATION)",
    )

    calcbasis = find_loops("ale_kn_calcbasisnd")
    assert_true(
        any(lp["classification"] == "op2_near_miss" and any(i["code"] == "E_PERMUTATION_INDIRECT_WRITE" for i in lp["issues"])
            and all(i["code"] != "E_INDIRECT_WRITE_CONFLICT" for i in lp["issues"])
            for lp in calcbasis),
        "ale_kn_calcbasisnd upgraded from non_op2 to op2_near_miss (E_PERMUTATION_INDIRECT_WRITE, no false race)",
    )

    getdt = find_loops("hydro_kn_getdt")
    assert_true(
        any(lp["classification"] == "op2_near_miss" and any(i["code"] == "E_ARGMIN_ARGMAX_REDUCTION" for i in lp["issues"])
            for lp in getdt),
        "hydro_kn_getdt flagged op2_near_miss (E_ARGMIN_ARGMAX_REDUCTION)",
    )

    mxgather = find_loops("utils_kn_mxgather1")
    assert_true(
        any(lp["classification"] == "non_op2" and any(i["code"] == "E_VARIABLE_ARITY_CSR" for i in lp["issues"])
            for lp in mxgather),
        "utils_kn_mxgather1 flagged non_op2 (E_VARIABLE_ARITY_CSR)",
    )

    # 7. Off-loop access audit
    ola_kinds = {o["kind"] for o in data["off_loop_accesses"]}
    assert_true("realloc" in ola_kinds, "Off-loop audit spotted MOVE_ALLOC dynamic reallocations")
    assert_true("scalar_access" in ola_kinds, "Off-loop audit spotted scalar accessor calls (utils_kn_get/set)")
    assert_true("whole_array_op" in ola_kinds, "Off-loop audit spotted whole-array operations on set dats")
    assert_true("scratch_conflict" in ola_kinds, "Off-loop audit spotted scratch cross-set conflicts")

    # 8. Redacted diagnostic bundle & reproducer verification
    repros = sorted(repro_dir.glob("*.anon.mlir"))
    assert_true(len(repros) >= 3, f"Emitted >=3 anonymized MLIR reproducers (got {len(repros)})")
    bundle_txt = bundle_path.read_text(encoding="utf-8")
    for forbidden in ("BookLeaf", "bookleaf", "elpressure", "ielnd", "rscratch", "hydro_kn", "/home/", ".f90", "_QM"):
        assert_true(forbidden not in bundle_txt, f"Zero-leak check on bundle markdown: '{forbidden}' absent")
    for rp in repros:
        rtxt = rp.read_text(encoding="utf-8")
        for forbidden in ("BookLeaf", "bookleaf", "elpressure", "ielnd", "rscratch", "hydro_kn", "/home/", ".f90", "_QM"):
            assert_true(forbidden not in rtxt, f"Zero-leak check on {rp.name}: '{forbidden}' absent")
        if fua_opt:
            assert_true(fua_opt.is_file(), f"fua-opt binary exists: {fua_opt}")
            proc = subprocess.run([str(fua_opt), "--fua-loop-analysis", str(rp)], capture_output=True, text=True)
            assert_true(proc.returncode == 0, f"fua-opt verified & re-analyzed {rp.name}")

    # 9. Cross-verify op2map MLIR & op2-mlir UMesh MLIR
    if fua_opt:
        assert_true(fua_opt.is_file(), f"fua-opt binary exists: {fua_opt}")
        proc = subprocess.run([str(fua_opt), str(op2map_path)], capture_output=True, text=True)
        assert_true(proc.returncode == 0, "fua-opt verified codebase.op2map.mlir round-trip")
    if umesh_opt:
        assert_true(umesh_opt.is_file(), f"umesh-opt binary exists: {umesh_opt}")
        proc = subprocess.run([str(umesh_opt), str(umesh_path), "-o", "/dev/null"], capture_output=True, text=True)
        assert_true(proc.returncode == 0, "op2-mlir umesh-opt verified raised_loops.umesh.mlir")

    print("\nALL BOOKLEAF_F90 GROUND-TRUTH VERIFICATION CHECKS PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
