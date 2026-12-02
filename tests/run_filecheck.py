#!/usr/bin/env python3
"""Minimal FileCheck test runner for CTest integration."""

import argparse
import subprocess
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--tool", required=True)
    parser.add_argument("--filecheck", required=True)
    parser.add_argument("--input", required=True)
    parser.add_argument("--tool-arg", action="append", default=[])
    parser.add_argument("--expect-fail", action="store_true")
    args = parser.parse_args()

    cmd = [args.tool, *args.tool_arg, args.input]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    combined = proc.stdout + ("\n" + proc.stderr if proc.stderr else "")
    if args.expect_fail:
        if proc.returncode == 0:
            sys.stderr.write(f"Expected failure but succeeded: {' '.join(cmd)}\n")
            return 1
    else:
        if proc.returncode != 0:
            sys.stderr.write(f"Tool failed ({proc.returncode}): {' '.join(cmd)}\n{combined}\n")
            return proc.returncode

    fc = subprocess.run(
        [args.filecheck, args.input],
        input=combined,
        text=True,
    )
    return fc.returncode


if __name__ == "__main__":
    raise SystemExit(main())
