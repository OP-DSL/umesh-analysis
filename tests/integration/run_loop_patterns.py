#!/usr/bin/env python3
"""Checks the analyzer against expectations written next to each loop in
tests/fixtures/{loop,csr}_patterns.f90, and that repeated runs are identical."""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def analyze(args, src: Path, out: Path) -> dict:
    hlfir = out.with_suffix(".hlfir")
    subprocess.run(
        [str(Path(args.flang_root) / "bin" / "flang"), "-fc1", "-emit-hlfir",
         "-mmlir", "--mlir-print-debuginfo", str(src), "-o", str(hlfir)],
        check=True, cwd=out.parent,
    )
    subprocess.run(
        [args.fua_analyze, "--input", str(hlfir), "--out-dir", str(out)],
        check=True, stdout=subprocess.DEVNULL,
    )
    return json.loads((out / "codebase_map.json").read_text())


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--fua-analyze", required=True)
    ap.add_argument("--flang-root", required=True)
    ap.add_argument("--fixture-dir", required=True)
    args = ap.parse_args()
    errors = []
    checked = 0
    with tempfile.TemporaryDirectory(prefix="fua_patterns_") as td:
        for name in ("loop_patterns", "csr_patterns"):
            src = Path(args.fixture_dir).resolve() / f"{name}.f90"
            cmap = analyze(args, src, Path(td) / name)
            loops = {l["source_line"]: l for l in cmap["loops"]
                     if l["loop_kind"] == "do_loop"}
            csr = {c["source_line"]: c for c in cmap["csr_loops"]}
            listed = {(c["enclosing_func"], c["source_line"])
                      for c in cmap["csr_loops"]}
            for l in cmap["loops"]:
                if any(i["code"] == "E_VARIABLE_ARITY_CSR" for i in l["issues"]
                       ) and (l["enclosing_func"], l["source_line"]) not in listed:
                    errors.append(f"{src.name}:{l['source_line']}: variable "
                                  "arity without a csr_loops entry")
            for no, line in enumerate(src.read_text().splitlines(), 1):
                where = f"{src.name}:{no}"
                if line.startswith("!"):
                    continue
                if m := re.search(r"! expect: (.*)$", line):
                    cls, role, *codes = m.group(1).split()
                    got = loops.get(no)
                    want = (cls, role, sorted(codes))
                    have = got and (
                        got["classification"], got["nest_role"],
                        sorted({i["code"] for i in got["issues"]}),
                    )
                    checked += 1
                    if have != want:
                        errors.append(f"{where}: want {want}, got {have}")
                if m := re.search(r"! unmatched: (.*)$", line):
                    got = csr.get(no)
                    have = got and got["row_form"] == "unmatched" and got["why_other"]
                    checked += 1
                    if have != m.group(1):
                        errors.append(f"{where}: want {m.group(1)!r}, got {have!r}")
                if m := re.search(r"! csr: (.*)$", line):
                    want = tuple(m.group(1).split())
                    got = csr.get(no)
                    have = got and (got["kind"], got["verdict"])
                    checked += 1
                    if have != want:
                        errors.append(f"{where}: want {want}, got {have}")
                    if "saves_flops" in want[1] and got and not (
                        got["flops_per_pair_if_values"]
                        <= got["flops_per_pair_general"]
                        < 2 * got["flops_per_entry"]
                    ):
                        errors.append(f"{where}: inconsistent flop counts")
            again = analyze(args, src, Path(td) / f"{name}_again")
            for f in sorted((Path(td) / name).iterdir()):
                other = Path(td) / f"{name}_again" / f.name
                if f.read_text().replace(name, "") != other.read_text().replace(
                    f"{name}_again", "").replace(name, ""):
                    errors.append(f"{f.name} differs between two runs")
            assert again["loops"]
    for e in errors:
        print("FAIL:", e, file=sys.stderr)
    print(f"{checked} expectations checked, {len(errors)} failed")
    return 1 if errors or checked < 25 else 0


if __name__ == "__main__":
    sys.exit(main())
