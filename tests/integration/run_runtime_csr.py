#!/usr/bin/env python3
"""Compile-and-run test: CSR probe, exclusive times, `if (..) return`, macro DO
headers, and the names-free aspects report. Results must match the
uninstrumented program exactly."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

FAILED = 0


def check(cond, msg: str) -> None:
    global FAILED
    print(("  OK: " if cond else "FAIL: ") + msg)
    FAILED += not cond


def run(cmd, **kw) -> str:
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                       timeout=100, **kw)
    if p.returncode:
        sys.exit(f"FAIL: {cmd}\n{p.stdout}\n{p.stderr}")
    return p.stdout


def main() -> int:
    ap = argparse.ArgumentParser()
    for a in ("fua-extract", "fua-analyze", "fua-instrument", "fua-opt",
              "fixture-dir", "flang-root"):
        ap.add_argument("--" + a, required=True)
    args = ap.parse_args()
    fc = shutil.which("gfortran")
    cc = shutil.which("gcc")
    if not fc or not cc:
        print("SKIP: needs gfortran and gcc")
        return 77

    with tempfile.TemporaryDirectory(prefix="fua_csr_") as td:
        t = Path(td)
        src = t / "src"
        shutil.copytree(Path(args.fixture_dir) / "runtime_csr", src)
        run([sys.executable, args.fua_extract, "scan", src, "--out-dir", t / "ext",
             "--project-name", "SecretCsr", "--fua-opt", args.fua_opt,
             "--flang-root", args.flang_root])
        analyze = [args.fua_analyze, "--manifest", t / "ext" / "project.fua.json"]
        run([*analyze, "--out-dir", t / "rep"])
        run([sys.executable, args.fua_instrument, "--src", src, "--map",
             t / "rep" / "codebase_map.json", "--out-dir", t / "inst"])
        rt = t / "inst" / "fua_rt"
        run(["bash", rt / "build_fua_rt.sh"], env={**os.environ, "FC": fc, "CC": cc})
        run([fc, "-O2", src / "csr_app.F90", "-o", t / "base"], cwd=t)
        run([fc, "-O2", f"-I{rt}", t / "inst" / "csr_app.F90", rt / "libfua_rt.a",
             "-lpthread", "-o", t / "app"], cwd=t)
        want = run([t / "base"])
        got = run([t / "app"], env={**os.environ, "FUA_RT_OUT": str(t / "rt")})
        check(want == got, "instrumented result is identical")

        prof_path = t / "rt" / "fua_runtime_rank0.json"
        prof = json.loads(prof_path.read_text())
        check(not any(p.get("missed_exits") for p in prof["procedures"]),
              "`if (..) return` closes its procedure frame")
        run([*analyze, "--runtime-profile", prof_path, "--out-dir", t / "fus"])
        cmap = json.loads((t / "fus" / "codebase_map.json").read_text())

        probes = [c for c in cmap["csr_loops"] if "probe" in c]
        check(len(probes) == 2, f"two CSR loops probed (got {len(probes)})")
        for c in probes:
            p = c["probe"]
            check(p["rows"] == 2000 and p["entries"] == 5998 and
                  p["diagonal"] == 2000 and p["unpaired"] == 0 and
                  p["duplicates"] == 0, "CSR structure counted correctly")
            check(c["verdict"] == "edge_loop_same_flops", "SpMV gains nothing")
        seen = {e["name"].split("E")[-1]: e.get("observed")
                for c in probes for e in c["entry_arrays"]}
        check(seen.get("val") == "symmetric_exact" and
              seen.get("wal") == "unrelated", f"value symmetry observed: {seen}")

        macro = [l.get("runtime", {}) for l in cmap["loops"]
                 if "secret_macro" in l["enclosing_func"]]
        check([(m.get("invocations"), m.get("max_trip")) for m in macro]
              == [(150, 2000)], "DO loop with macro bounds is timed")

        for f in ("codebase_aspects.json", "codebase_aspects.md"):
            text = (t / "fus" / f).read_text().lower()
            leaks = [w for w in ("secret", "csr_app", "spmv", "wal", str(t).lower())
                     if w in text]
            check(not leaks, f"{f} contains no names from the code {leaks}")
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
