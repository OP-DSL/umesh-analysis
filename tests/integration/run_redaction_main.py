#!/usr/bin/env python3
"""The redacted bundle must not name the main program or its internal procedures."""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def main() -> int:
    ap = argparse.ArgumentParser()
    for a in ("fua-extract", "fua-analyze", "fua-opt", "fixture-dir", "flang-root"):
        ap.add_argument("--" + a, required=True)
    args = ap.parse_args()
    failed = 0

    def check(cond, msg: str) -> None:
        nonlocal failed
        print(("  OK: " if cond else "FAIL: ") + msg)
        failed += not cond

    with tempfile.TemporaryDirectory(prefix="fua_redact_") as td:
        t = Path(td)
        (t / "src").mkdir()
        shutil.copy(Path(args.fixture_dir) / "redaction_main.f90", t / "src" / "a.f90")
        for cmd in (
            [sys.executable, args.fua_extract, "scan", t / "src", "--out-dir",
             t / "ext", "--project-name", "P", "--fua-opt", args.fua_opt,
             "--flang-root", args.flang_root],
            [args.fua_analyze, "--manifest", t / "ext" / "project.fua.json",
             "--out-dir", t / "rep", "--emit-llm-diagnostics"],
        ):
            p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                               timeout=60)
            if p.returncode:
                sys.exit(f"FAIL: status {p.returncode}\n{p.stdout}\n{p.stderr}")
        files = [f for f in (t / "rep" / "redacted_diagnostics").rglob("*") if f.is_file()]
        text = "\n".join(f.read_text() for f in files)
        check("fir.host_symbol" in text, "an internal procedure is exported")
        check(len(files) >= 3, "the main program is exported too")
        check(not re.search(r"secret|e2n|_QQ|_Q[MFP]", text, re.I),
              "no name from the source remains")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
