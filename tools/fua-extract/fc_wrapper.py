#!/usr/bin/env python3
"""Build-system compiler wrapper (FC=fc_wrapper.py) to intercept Fortran builds."""

from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

FORTRAN_SUFFIXES = {
    ".f", ".F", ".f77", ".F77", ".f90", ".F90", ".f95", ".F95", ".f03", ".F03", ".f08", ".F08"
}


def main() -> int:
    real_fc = os.environ.get("FUA_REAL_FC", "")
    log_path = os.environ.get("FUA_WRAP_LOG", "")
    flang_bin = os.environ.get("FUA_FLANG_BIN", "")
    hlfir_dir = os.environ.get("FUA_HLFIR_DIR", "")
    mod_dir = os.environ.get("FUA_MOD_DIR", "")
    intrinsic_dir = os.environ.get("FUA_INTRINSIC_DIR", "")

    argv = sys.argv[1:]
    sources: list[str] = []
    defines: list[str] = []
    includes: list[str] = []
    extra_flags: list[str] = []

    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg in ("-I", "-J", "-module"):
            if i + 1 < len(argv):
                includes.append(argv[i + 1])
                i += 2
                continue
        elif arg.startswith("-I"):
            includes.append(arg[2:])
        elif arg.startswith("-D"):
            defines.append(arg[2:])
        elif arg == "-D" and i + 1 < len(argv):
            defines.append(argv[i + 1])
            i += 2
            continue
        elif arg in ("-fdefault-real-8", "-r8", "-fdefault-integer-8", "-i8", "-ffixed-form", "-ffree-form"):
            extra_flags.append(arg)
        elif not arg.startswith("-") and Path(arg).suffix in FORTRAN_SUFFIXES:
            sources.append(str(Path(arg).resolve()))
        i += 1

    # Record invocation in wrap log for manifest construction.
    if log_path and sources:
        entry = {
            "cwd": os.getcwd(),
            "sources": sources,
            "defines": defines,
            "includes": includes,
            "extra_flags": extra_flags,
        }
        with open(log_path, "a", encoding="utf-8") as fh:
            fh.write(json.dumps(entry) + "\n")

    # Emit HLFIR in shadow directory if configured.
    if flang_bin and hlfir_dir and sources:
        Path(hlfir_dir).mkdir(parents=True, exist_ok=True)
        Path(mod_dir).mkdir(parents=True, exist_ok=True)
        for src in sources:
            src_path = Path(src)
            out_hlfir = Path(hlfir_dir) / f"{src_path.stem}.hlfir"
            cmd = [
                flang_bin,
                "-fc1",
                "-emit-hlfir",
                "-mmlir",
                "--mlir-print-debuginfo",
                "-fintrinsic-modules-path",
                intrinsic_dir,
                "-module-dir",
                mod_dir,
                "-I",
                mod_dir,
            ]
            for inc in includes:
                cmd.extend(["-I", inc])
            if src_path.suffix.isupper() or defines:
                cmd.append("-cpp")
            for d in defines:
                cmd.extend(["-D", d])
            cmd.extend(["-o", str(out_hlfir), src])
            subprocess.run(cmd, check=False)

    # Forward to real compiler if requested so the build finishes normally.
    if real_fc:
        return subprocess.run([real_fc, *argv], check=False).returncode
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
