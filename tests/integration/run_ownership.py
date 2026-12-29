#!/usr/bin/env python3
"""Compile-and-run test of FUA_RT_OWNERSHIP and FUA_RT_TRACE."""

from __future__ import annotations

import argparse
import os
import re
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


def run(cmd, codes=(0,), **kw) -> str:
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                       timeout=100, **kw)
    if p.returncode not in codes:
        sys.exit(f"FAIL: {cmd}: status {p.returncode}\n{p.stdout}\n{p.stderr}")
    return p.stdout


def main() -> int:
    ap = argparse.ArgumentParser()
    for a in ("fua-extract", "fua-analyze", "fua-instrument", "fua-ownership",
              "fua-trace-diff", "fua-opt", "fixture-dir", "flang-root"):
        ap.add_argument("--" + a, required=True)
    args = ap.parse_args()
    fc, cc = shutil.which("gfortran"), shutil.which("gcc")
    if not fc or not cc or not sys.platform.startswith("linux"):
        print("SKIP: needs Linux with gfortran and gcc")
        return 77
    py = sys.executable
    with tempfile.TemporaryDirectory(prefix="fua_own_") as td:
        t = Path(td)
        src = t / "src"
        shutil.copytree(Path(args.fixture_dir) / "runtime_ownership", src)
        run([py, args.fua_extract, "scan", src, "--out-dir", t / "ext",
             "--project-name", "Own", "--fua-opt", args.fua_opt,
             "--flang-root", args.flang_root])
        run([args.fua_analyze, "--manifest", t / "ext" / "project.fua.json",
             "--out-dir", t / "rep"])
        run([py, args.fua_instrument, "--src", src, "--map",
             t / "rep" / "codebase_map.json", "--out-dir", t / "inst",
             "--all-procs"])
        rt = t / "inst" / "fua_rt"
        run(["bash", rt / "build_fua_rt.sh"], env={**os.environ, "FC": fc, "CC": cc})
        for exe, flags in (("app", []), ("bug", ["-DPLANT_BUG"])):
            run([fc, "-O1", "-g", *flags, f"-I{rt}", t / "inst" / "own_app.F90",
                 rt / "libfua_rt.a", "-lpthread", "-Wl,--export-dynamic",
                 "-o", t / exe], cwd=t)

        def execute(exe, out, **env):
            d = t / out
            d.mkdir()
            return run([t / exe], cwd=d, env={**os.environ, "FUA_RT_OUT": ".",
                                              **env}), d

        plain, d0 = execute("app", "r0")
        own, d1 = execute("app", "r1", FUA_RT_OWNERSHIP="1",
                          LD_PRELOAD=str(rt / "libfua_rt_preload.so"))
        check(plain == own, "results are unchanged under ownership tracking")
        check((d0 / "q.bin").read_bytes() == (d1 / "q.bin").read_bytes(),
              "a protected array passed to write() arrives intact")
        run([py, args.fua_ownership, d1 / "fua_ownership_rank0.json",
             "--out-dir", t / "own"])
        text = (t / "own" / "ownership.md").read_text()
        rows = {m[1]: (int(m[2]), m[3].strip(), m[4].strip()) for m in re.finditer(
            r"^\| own_mod::(\w+) \| (\d+) \| (.*?) \| (.*?) \|$", text, re.M)}
        check(set(rows) == {"host_monitor", "host_inlet", "host_dump"},
              f"exactly the host regions are listed: {rows}")
        check(rows.get("host_monitor", (0,))[0] == 20 and
              rows["host_monitor"][2] == "", "host_monitor: 20 downloads, read only")
        check(rows.get("host_inlet", ("", "", ""))[2] != "", "host_inlet writes")
        check("| loops with accesses missing from their declaration | 0 |" in text,
              "accesses made inside the called kernel are declared")
        summary = (t / "own" / "ownership_summary.md").read_text()
        check("own_mod" not in summary and "host_monitor" not in summary,
              "summary has no names from the code")

        for exe, out in (("app", "t0"), ("app", "t1"), ("bug", "t2")):
            execute(exe, out, FUA_RT_TRACE="1")
        diff = [py, args.fua_trace_diff, "--table", rt / "fua_rt_table.c",
                t / "t0" / "fua_trace_rank0.bin"]
        check("bitwise identical" in run([*diff, t / "t1" / "fua_trace_rank0.bin"]),
              "two runs of one program are identical")
        out = run([*diff, t / "t2" / "fua_trace_rank0.bin"], codes=(1,))
        first = re.search(r"first difference: .*", out)
        check(first and "own_mod::update" in first[0] and "execution 7" in first[0],
              f"planted 1e-9 error located: {first and first[0]}")
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
