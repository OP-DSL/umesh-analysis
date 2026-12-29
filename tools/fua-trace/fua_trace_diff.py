#!/usr/bin/env python3
"""Find the first loop whose results differ between two traced runs.

  fua_trace_diff.py --table inst/fua_rt/fua_rt_table.c ref.bin new.bin
                    [--repeat ref2.bin]

With --repeat, a second run of the reference program, arrays that differ
between those two runs (elements never initialized, timers) are left out.

Exit status: 0 bitwise identical, 1 different, 2 the runs executed different
loops (control flow diverged).
"""

from __future__ import annotations

import argparse
import collections
import re
import struct
from pathlib import Path

REC = struct.Struct("<iiqQddd")
BLOCK = REC.size * 65536


def records(path):
    with open(path, "rb") as f:
        while chunk := f.read(BLOCK):
            yield from REC.iter_unpack(chunk[: len(chunk) // REC.size * REC.size])


def load_table(path):
    text = Path(path).read_text()
    args = {}
    for m in re.finditer(r"fua_args_(\d+)\[\] = \{(.*?)\n\};", text, re.S):
        for a in re.finditer(r'\{(\d+), "([^"]*)", "([^"]*)"', m[2]):
            args[int(m[1]), int(a[1])] = a[2]
    loops = {
        int(m[1]): (m[3], f"{m[4]}:{m[5]}")
        for m in re.finditer(
            r'\{(\d+), "([^"]*)", "([^"]*)", "([^"]*)", (\d+), \d+, ', text)
    }
    return loops, args


def drift(a, b):
    """Lower bound on the relative difference, from the norms."""
    scale = max(a[5], b[5])
    if scale == 0:
        return 0.0
    return max(abs(a[4] - b[4]), abs(a[5] - b[5])) / scale


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("ref")
    ap.add_argument("new")
    ap.add_argument("--table", required=True)
    ap.add_argument("--repeat", help="second run of the reference program")
    ap.add_argument("--top", type=int, default=10)
    args = ap.parse_args()
    loops, names = load_table(args.table)

    def where(r):
        proc, site = loops.get(r[0], ("?", "?"))
        return f"{site} ({proc}), array {names.get((r[0], r[1]), '?')}"

    noisy = set()
    if args.repeat:
        for a, b in zip(records(args.ref), records(args.repeat)):
            if a[:3] == b[:3] and a[3] != b[3]:
                noisy.add(a[:2])
        for loop, slot in sorted(noisy):
            print("not reproducible, left out: " + where((loop, slot)))

    n = differing = 0
    runs = collections.Counter()
    first = None
    worst = {}
    a_it, b_it = records(args.ref), records(args.new)
    while True:
        a, b = next(a_it, None), next(b_it, None)
        if a is None and b is None:
            break
        if a is None or b is None or a[:3] != b[:3]:
            print(f"after {n} records the runs execute different loops:")
            print(f"  ref: {where(a) if a else 'ended'}")
            print(f"  new: {where(b) if b else 'ended'}")
            if first:
                print("first difference in results: " + first)
            return 2
        n += 1
        runs[a[0], a[1]] += 1
        if a[3] == b[3] or a[:2] in noisy:
            continue
        differing += 1
        d = drift(a, b)
        if first is None:
            first = f"{where(a)}, execution {runs[a[0], a[1]]}, norms differ by {d:.1e}, largest value {a[6]:.1e}"
        if d > worst.get((a[0], a[1]), (-1.0,))[0]:
            worst[a[0], a[1]] = (d, a[6], where(a))
    if not differing:
        print(f"{n} loop results compared: bitwise identical")
        return 0
    print(f"{differing} of {n} loop results differ")
    print("first difference: " + first)
    print("largest relative difference in norms (largest value in the array):")
    for d, big, w in sorted(worst.values(), reverse=True)[: args.top]:
        print(f"  {d:.1e} ({big:.1e})  {w}")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
