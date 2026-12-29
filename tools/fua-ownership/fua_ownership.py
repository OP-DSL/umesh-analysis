#!/usr/bin/env python3
"""Turn ownership records (FUA_RT_OWNERSHIP=1) into a list of code regions that
need host_begin/host_end, and of loops whose declared accesses are incomplete.

  fua_ownership.py rt/fua_ownership_rank*.json --out-dir report

Records of several ranks, or of runs with different inputs, are combined: a
region is needed if any run needed it. Writes
  ownership.md          with names, to place the brackets
  ownership_summary.md  counts only, no names from the code
"""

from __future__ import annotations

import argparse
import collections
import json
import re
import subprocess
from pathlib import Path

OWN_FRAMES = re.compile(
    r"^(on_segv|access_rec|record_site|fua_|__fua_|__restore_rt|announce)")


def demangle(name: str) -> str:
    m = re.match(r"^__(\w+)_MOD_(\w+)$", name) or re.match(
        r"^(\w+)_mp_(\w+?)_?$", name)  # gfortran, ifort/ifx
    return f"{m[1]}::{m[2]}".lower() if m else name.split(".")[0]


def resolve_frames(records):
    """(binary, address) -> (procedure, source line), needs addr2line."""
    want = collections.defaultdict(set)
    for r in records:
        for s in r["sites"]:
            for binary, addr in s["frames"]:
                want[binary].add(int(addr, 16) - 1)
    out = {}
    for binary, addrs in want.items():
        if not Path(binary).is_file():
            continue
        addrs = sorted(addrs)
        try:
            text = subprocess.run(
                ["addr2line", "-f", "-C", "-e", binary],
                input="\n".join(map(hex, addrs)), capture_output=True, text=True,
            ).stdout.splitlines()
        except OSError:
            return out
        for a, fn, loc in zip(addrs, text[::2], text[1::2]):
            out[binary, a] = (demangle(fn.split(".constprop")[0]), loc)
    return out


def innermost(site, frames):
    """First frame that belongs to the application."""
    for binary, addr in site["frames"]:
        if ".so" in Path(binary).name:
            continue
        fn, loc = frames.get((binary, int(addr, 16) - 1), ("??", "??:0"))
        if fn != "??" and not OWN_FRAMES.match(fn) and "_gfortran" not in fn:
            line = loc.split(" ")[0]
            return fn, "" if line.startswith("??") else line
    return site["proc"] or "(unknown)", ""


def table(rows, head):
    yield "| " + " | ".join(head) + " |"
    yield "|" + "---|" * len(head)
    for r in rows:
        yield "| " + " | ".join(str(c) for c in r) + " |"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("records", nargs="+")
    ap.add_argument("--out-dir", default=".")
    ap.add_argument("--often", type=int, default=10,
                    help="transfers in one run that make a region 'repeated'")
    args = ap.parse_args()
    records = [json.loads(Path(p).read_text()) for p in args.records]
    frames = resolve_frames(records)

    regions = collections.defaultdict(
        lambda: {"r": set(), "w": set(), "moved": collections.Counter()})
    loops = collections.defaultdict(lambda: collections.defaultdict(set))
    outside = set()
    for n, rec in enumerate(records):
        for s in rec["sites"]:
            kind = s["kind"]
            if kind.startswith("host_"):
                proc, _ = innermost(s, frames)
                reg = regions[proc]
                reg["w" if kind == "host_write" else "r"].add(s["array"])
                reg["moved"][n] += s["transfers"]
            elif kind == "not_isolated":
                outside.add(s["array"])
            else:
                fn, line = innermost(s, frames)
                loops[s["loop"]][kind].add(f"{s['array']} in {line or fn}")

    def moved(reg):
        return max(reg["moved"].values(), default=0)

    need = {p: r for p, r in regions.items() if moved(r)}
    often = {p: r for p, r in need.items() if moved(r) >= args.often}
    undeclared = {l: k for l, k in loops.items()
                  if k["undeclared_read"] or k["undeclared_write"]}
    unchecked = {l: k for l, k in loops.items() if l not in undeclared}
    tot = collections.Counter()
    for rec in records:
        for k in ("device_loop_runs", "uploads", "upload_bytes", "downloads",
                  "download_bytes", "sites_lost"):
            tot[k] += rec[k]

    summary = [
        "# Data ownership rehearsal", "",
        "Counts only: no names from the code.", "",
        *table([
            ("runs or ranks combined", len(records)),
            ("device loops executed", tot["device_loop_runs"]),
            ("procedures touching device arrays from the host", len(regions)),
            ("... that needed a transfer (host_begin/host_end)", len(need)),
            (f"... {args.often} or more times in a run", len(often)),
            ("... of these, read only", sum(not r["w"] for r in often.values())),
            ("transfers host to device", tot["uploads"]),
            ("transfers device to host", tot["downloads"]),
            ("MB moved", round((tot["upload_bytes"] + tot["download_bytes"]) / 1e6)),
            ("loops with accesses missing from their declaration", len(undeclared)),
            ("loops that could not be checked fully", len(unchecked)),
            ("arrays outside the check (static, stack or small)", len(outside)),
            ("records dropped (table full)", tot["sites_lost"]),
        ], ("", "")), "",
    ]
    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    (out / "ownership_summary.md").write_text("\n".join(summary))

    named = summary[:1] + summary[4:] + [
        "## Host regions", "",
        "A region with no transfers was reached only while the host copy was "
        "valid in these runs; other inputs may differ.", "",
        *table([(p, moved(r), ", ".join(sorted(r["r"] - r["w"])),
                 ", ".join(sorted(r["w"])))
                for p, r in sorted(regions.items(),
                                   key=lambda x: (-moved(x[1]), x[0]))],
               ("procedure", "transfers", "reads", "writes")), "",
        "## Loops with undeclared accesses", "",
        *table([(l, "; ".join(sorted(k["undeclared_read"])),
                 "; ".join(sorted(k["undeclared_write"])))
                for l, k in sorted(undeclared.items())],
               ("loop", "reads", "writes")), "",
        "## Loops not fully checked", "",
        "Arrays whose address the instrumentation could not report.", "",
        *table([(l, "; ".join(sorted(k["unchecked"])))
                for l, k in sorted(unchecked.items())], ("loop", "seen")), "",
        "## Arrays outside the check", "", ", ".join(sorted(outside)) or "none", "",
    ]
    (out / "ownership.md").write_text("\n".join(named))
    print("\n".join(summary[4:]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
