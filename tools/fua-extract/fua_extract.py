#!/usr/bin/env python3
"""fua-extract: Flang 23.1 HLFIR extraction driver for large Fortran codebases."""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

from dep_graph import (
    SourceUnitInfo,
    build_dependency_graph,
    discover_sources,
    filter_included_fragments,
    scan_source_file,
)
from stub_generator import (
    GeneratedStub,
    generate_missing_include_stubs,
    generate_module_stub,
)


def detect_flang_tools(flang_root: Path | None) -> tuple[Path, Path, str]:
    candidates: list[Path] = []
    if flang_root:
        candidates.append(flang_root / "bin" / "flang")
        candidates.append(flang_root / "bin" / "flang-23")
    for env_var in ("FUA_LLVM_PREFIX", "FLANG_INSTALL_PATH", "LLVM_INSTALL_PATH"):
        val = os.environ.get(env_var)
        if val:
            candidates.append(Path(val) / "bin" / "flang")
            candidates.append(Path(val) / "bin" / "flang-23")
    repo_root = Path(__file__).resolve().parents[2]
    candidates.append(repo_root / "third_party" / "llvm-install" / "bin" / "flang")
    candidates.append(Path("/usr/lib/llvm-23/bin/flang"))
    candidates.append(Path("/opt/llvm-23/bin/flang"))
    for name in ("flang", "flang-23"):
        found = shutil.which(name)
        if found:
            candidates.append(Path(found))
    candidates.append(
        Path.home() / "MLIR" / "lib_install" / "llvm-project-23.1.0-flang" / "bin" / "flang"
    )

    flang_bin: Path | None = None
    for cand in candidates:
        if cand.is_file():
            flang_bin = cand.resolve()
            break
    if flang_bin is None:
        raise FileNotFoundError(
            "Could not locate Flang 23 binary; install via scripts/install-deps-ubuntu.sh or "
            "scripts/install-llvm-flang.sh, or pass --flang-root /path/to/llvm-flang"
        )

    res = subprocess.run(
        [str(flang_bin), "-print-file-name=iso_c_binding.mod"],
        check=True,
        capture_output=True,
        text=True,
    )
    iso_mod = Path(res.stdout.strip())
    if not iso_mod.is_file():
        raise FileNotFoundError(
            f"Flang intrinsic module iso_c_binding.mod not found (got '{iso_mod}')"
        )

    ver_res = subprocess.run(
        [str(flang_bin), "--version"],
        check=True,
        capture_output=True,
        text=True,
    )
    version = ver_res.stdout.splitlines()[0].strip() if ver_res.stdout else "flang"
    return flang_bin, iso_mod.parent, version


def sanitize_flang_stderr(stderr: str) -> list[str]:
    """Strip paths, line numbers, source snippets, and quoted identifiers from Flang errors."""
    templates: list[str] = []
    seen: set[str] = set()
    for line in stderr.splitlines():
        m = re.search(r":\d+:\d+:\s*(error|warning):\s*(.+)$", line)
        if not m:
            continue
        severity, msg = m.group(1), m.group(2)
        # Redact single- and double-quoted identifiers/paths.
        msg = re.sub(r"'[^']*'", "'<ID>'", msg)
        msg = re.sub(r'"[^"]*"', '"<STR>"', msg)
        msg = re.sub(r"/[^\s:,]+", "<PATH>", msg)
        entry = f"{severity}: {msg}"
        if entry not in seen:
            seen.add(entry)
            templates.append(entry)
    return templates


def detect_bytecode_tool(flang_bin: Path, explicit_opt: Path | None = None) -> Path | None:
    """Locate fua-opt or fir-opt for compact MLIR bytecode emission."""
    candidates: list[Path] = []
    if explicit_opt:
        candidates.append(explicit_opt)
    here = Path(__file__).resolve()
    # Installed layout (<prefix>/share/fua/fua-extract -> <prefix>/bin/fua-opt)
    if len(here.parents) >= 4:
        candidates.append(here.parents[3] / "bin" / "fua-opt")
    # In-tree build layout (<repo>/tools/fua-extract -> <repo>/build/bin/fua-opt)
    if len(here.parents) >= 3:
        candidates.append(here.parents[2] / "build" / "bin" / "fua-opt")
    for name in ("fua-opt", "fir-opt"):
        found = shutil.which(name)
        if found:
            candidates.append(Path(found))
    candidates.append(flang_bin.parent / "fir-opt")
    for cand in candidates:
        if cand.is_file():
            return cand.resolve()
    return None


def run_flang_hlfir(
    flang_bin: Path,
    intrinsic_dir: Path,
    mod_dir: Path,
    include_dirs: list[Path],
    defines: list[str],
    extra_flags: list[str],
    source: Path,
    out_hlfir: Path,
    preprocessed: bool,
    emit_bytecode: bool = False,
    fir_opt_bin: Path | None = None,
) -> tuple[bool, str]:
    out_hlfir.parent.mkdir(parents=True, exist_ok=True)
    use_pipe_bc = emit_bytecode and fir_opt_bin is not None and fir_opt_bin.is_file()
    cmd = [
        str(flang_bin),
        "-fc1",
        "-emit-hlfir",
        "-mmlir",
        "--mlir-print-debuginfo",
        "-fintrinsic-modules-path",
        str(intrinsic_dir),
        "-module-dir",
        str(mod_dir),
        "-I",
        str(mod_dir),
        "-I",
        str(source.parent),
    ]
    for inc in include_dirs:
        cmd.extend(["-I", str(inc)])
    if preprocessed:
        cmd.append("-cpp")
        for d in defines:
            cmd.extend(["-D", d])
    cmd.extend(extra_flags)

    if use_pipe_bc:
        bc_path = out_hlfir.with_suffix(".hlfir.mlirbc")
        flang_cmd = cmd + ["-o", "-", str(source)]
        opt_cmd = [str(fir_opt_bin), "--emit-bytecode", "-", "-o", str(bc_path)]
        p_flang = subprocess.Popen(
            flang_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE
        )
        p_opt = subprocess.Popen(
            opt_cmd, stdin=p_flang.stdout, stdout=subprocess.PIPE, stderr=subprocess.PIPE
        )
        assert p_flang.stdout is not None
        p_flang.stdout.close()
        _, opt_err_b = p_opt.communicate()
        _, flang_err_b = p_flang.communicate()
        flang_err = flang_err_b.decode("utf-8", errors="replace")
        if p_flang.returncode != 0:
            if bc_path.exists():
                bc_path.unlink()
            return False, flang_err
        if p_opt.returncode == 0 and bc_path.is_file():
            return True, flang_err
        # Fall back to textual HLFIR if bytecode tool rejected input
        if bc_path.exists():
            bc_path.unlink()

    cmd.extend(["-o", str(out_hlfir), str(source)])
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        if out_hlfir.exists():
            out_hlfir.unlink()
        return False, proc.stderr
    return True, proc.stderr


def cmd_scan(args: argparse.Namespace) -> int:
    src_dir = Path(args.src_dir).resolve()
    out_dir = Path(args.out_dir).resolve()
    hlfir_dir = out_dir / "hlfir"
    mod_dir = out_dir / "mods"
    stub_dir = out_dir / "stubs"
    for d in (out_dir, hlfir_dir, mod_dir, stub_dir):
        d.mkdir(parents=True, exist_ok=True)

    flang_bin, intrinsic_dir, flang_version = detect_flang_tools(
        Path(args.flang_root) if args.flang_root else None
    )
    fir_opt_bin = detect_bytecode_tool(
        flang_bin, Path(args.fua_opt) if getattr(args, "fua_opt", None) else None
    )

    define_names = {d.split("=", 1)[0] for d in args.define}
    sources = discover_sources(
        src_dir, excludes=args.exclude, include_fixed=args.include_fixed
    )
    if not sources:
        sys.stderr.write(f"error: no Fortran source files found under {src_dir}\n")
        return 1

    user_include_dirs = [Path(p).resolve() for p in args.include]
    unit_infos = [
        scan_source_file(p, src_dir, define_names, force_cpp=args.cpp)
        for p in sources
    ]
    if not args.keep_included:
        unit_infos, skipped_inc = filter_included_fragments(unit_infos, user_include_dirs)
        if skipped_inc and not args.quiet:
            print(f"[fua-extract] Skipped {skipped_inc} Fortran INCLUDE fragment(s)")
    dag = build_dependency_graph(unit_infos)

    if dag.duplicate_modules:
        sys.stderr.write("warning: duplicate module definitions detected:\n")
        for mod, files in sorted(dag.duplicate_modules.items()):
            sys.stderr.write(f"  module {mod}: {', '.join(files)}\n")

    created_inc_stubs = generate_missing_include_stubs(unit_infos, user_include_dirs, stub_dir)
    include_dirs = user_include_dirs + [stub_dir]

    generated_stubs: list[GeneratedStub] = []
    if args.auto_stubs and dag.external_modules:
        for mod_name, syms in sorted(dag.external_modules.items()):
            stub = generate_module_stub(mod_name, syms, unit_infos, stub_dir)
            ok, err = run_flang_hlfir(
                flang_bin,
                intrinsic_dir,
                mod_dir,
                include_dirs,
                [],
                [],
                stub.source_path,
                stub_dir / f"{mod_name}.stub.hlfir",
                preprocessed=False,
            )
            if ok:
                generated_stubs.append(stub)
            else:
                sys.stderr.write(f"warning: failed to compile stub module '{mod_name}': {err}\n")

    # Compile each DAG level in parallel.
    manifest_units: list[dict[str, object]] = []
    succeeded = 0
    failed = 0
    unit_counter = 0

    def compile_one(unit: SourceUnitInfo, uid: str) -> dict[str, object]:
        safe_stem = unit.rel_path.replace("/", "__").replace("\\", "__")
        out_hlfir = hlfir_dir / f"{safe_stem}.hlfir"
        ok, stderr = run_flang_hlfir(
            flang_bin=flang_bin,
            intrinsic_dir=intrinsic_dir,
            mod_dir=mod_dir,
            include_dirs=include_dirs,
            defines=args.define,
            extra_flags=args.flang_flag,
            source=unit.path,
            out_hlfir=out_hlfir,
            preprocessed=unit.preprocessed,
            emit_bytecode=args.bytecode,
            fir_opt_bin=fir_opt_bin,
        )
        final_artifact = (
            out_hlfir.with_suffix(".hlfir.mlirbc")
            if (args.bytecode and out_hlfir.with_suffix(".hlfir.mlirbc").is_file())
            else out_hlfir
        )
        if not ok and args.stub_on_failure and unit.defines:
            # Synthesize fallback stub .mod for failed modules so dependents still compile.
            for mod in unit.defines:
                fb_stub = generate_module_stub(mod, set(), unit_infos, stub_dir)
                run_flang_hlfir(
                    flang_bin,
                    intrinsic_dir,
                    mod_dir,
                    include_dirs,
                    [],
                    [],
                    fb_stub.source_path,
                    stub_dir / f"fallback_{mod}.stub.hlfir",
                    preprocessed=False,
                )
        return {
            "unit_id": uid,
            "source_path": str(unit.path),
            "rel_path": unit.rel_path,
            "hlfir_path": str(final_artifact) if ok else "",
            "modules_defined": unit.defines,
            "modules_used": [u.module for u in unit.uses if not u.intrinsic],
            "status": "ok" if ok else "failed",
            "error_summary": stderr.splitlines()[:8] if not ok else [],
            "sanitized_errors": sanitize_flang_stderr(stderr) if not ok else [],
        }

    for level_idx, level in enumerate(dag.levels):
        assigned = []
        for unit in level:
            unit_counter += 1
            assigned.append((unit, f"tu_{unit_counter:04d}"))
        workers = min(max(1, args.jobs), len(assigned))
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
            futs = [pool.submit(compile_one, u, uid) for u, uid in assigned]
            for fut in futs:
                rec = fut.result()
                manifest_units.append(rec)
                if rec["status"] == "ok":
                    succeeded += 1
                else:
                    failed += 1
                    if not args.quiet:
                        sys.stderr.write(
                            f"[fua-extract] FAILED {rec['rel_path']}: "
                            f"{'; '.join(rec['sanitized_errors'][:2]) or 'flang error'}\n"
                        )

    manifest = {
        "schema_version": 1,
        "project_name": args.project_name or src_dir.name,
        "flang_version": flang_version,
        "extraction_mode": "scan",
        "source_root": str(src_dir),
        "hlfir_dir": str(hlfir_dir),
        "mod_dir": str(mod_dir),
        "defines": args.define,
        "units": manifest_units,
        "external_stubs": [
            {
                "module_name": s.module_name,
                "category": s.category,
                "stub_source": str(s.source_path),
            }
            for s in generated_stubs
        ],
        "include_stubs": [str(p) for p in created_inc_stubs],
        "stats": {
            "total": len(manifest_units),
            "succeeded": succeeded,
            "failed": failed,
            "stubbed_modules": len(generated_stubs),
        },
    }

    manifest_path = out_dir / "project.fua.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(
        f"[fua-extract] Extracted {succeeded}/{len(manifest_units)} units "
        f"({failed} failed, {len(generated_stubs)} external stubs) -> {manifest_path}"
    )
    return 0 if succeeded > 0 else 1


def cmd_wrap(args: argparse.Namespace) -> int:
    out_dir = Path(args.out_dir).resolve()
    hlfir_dir = out_dir / "hlfir"
    mod_dir = out_dir / "mods"
    out_dir.mkdir(parents=True, exist_ok=True)
    hlfir_dir.mkdir(parents=True, exist_ok=True)
    mod_dir.mkdir(parents=True, exist_ok=True)

    flang_bin, intrinsic_dir, flang_version = detect_flang_tools(
        Path(args.flang_root) if args.flang_root else None
    )
    wrapper = Path(__file__).resolve().parent / "fc_wrapper.py"
    log_path = out_dir / "wrap_log.jsonl"
    if log_path.exists():
        log_path.unlink()

    env = os.environ.copy()
    env["FUA_FLANG_BIN"] = str(flang_bin)
    env["FUA_INTRINSIC_DIR"] = str(intrinsic_dir)
    env["FUA_HLFIR_DIR"] = str(hlfir_dir)
    env["FUA_MOD_DIR"] = str(mod_dir)
    env["FUA_WRAP_LOG"] = str(log_path)
    if args.real_fc:
        env["FUA_REAL_FC"] = args.real_fc
    env["FC"] = str(wrapper)

    proc = subprocess.run(args.build_cmd, env=env, check=False)

    units = []
    if log_path.is_file():
        idx = 0
        for line in log_path.read_text(encoding="utf-8").splitlines():
            rec = json.loads(line)
            for src in rec["sources"]:
                idx += 1
                sp = Path(src)
                hlfir = hlfir_dir / f"{sp.stem}.hlfir"
                ok = hlfir.is_file()
                units.append({
                    "unit_id": f"tu_{idx:04d}",
                    "source_path": src,
                    "rel_path": sp.name,
                    "hlfir_path": str(hlfir) if ok else "",
                    "modules_defined": [],
                    "modules_used": [],
                    "status": "ok" if ok else "failed",
                    "error_summary": [],
                    "sanitized_errors": [],
                })

    manifest = {
        "schema_version": 1,
        "project_name": args.project_name or out_dir.name,
        "flang_version": flang_version,
        "extraction_mode": "wrap",
        "source_root": os.getcwd(),
        "hlfir_dir": str(hlfir_dir),
        "mod_dir": str(mod_dir),
        "units": units,
        "external_stubs": [],
        "stats": {
            "total": len(units),
            "succeeded": sum(1 for u in units if u["status"] == "ok"),
            "failed": sum(1 for u in units if u["status"] != "ok"),
            "stubbed_modules": 0,
        },
    }
    manifest_path = out_dir / "project.fua.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return proc.returncode


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_scan = sub.add_parser("scan", help="Scan a Fortran source tree and extract HLFIR")
    p_scan.add_argument("src_dir", help="Root directory containing Fortran sources")
    p_scan.add_argument("--out-dir", required=True, help="Output directory for HLFIR and manifest")
    p_scan.add_argument("--flang-root", help="Path to LLVM/Flang 23.1 install prefix")
    p_scan.add_argument("--project-name", help="Optional project name for manifest")
    p_scan.add_argument("-D", "--define", action="append", default=[], help="Preprocessor define")
    p_scan.add_argument("-I", "--include", action="append", default=[], help="Include directory")
    p_scan.add_argument("--exclude", action="append", default=[], help="Glob/substring to exclude")
    p_scan.add_argument("--flang-flag", action="append", default=[], help="Extra flag for flang -fc1")
    p_scan.add_argument("--cpp", action="store_true", help="Force preprocessing on all files")
    p_scan.add_argument("--include-fixed", action="store_true", help="Include fixed-form .f/.F files")
    p_scan.add_argument("--auto-stubs", action="store_true", default=True,
                        help="Auto-generate stub .mod files for unresolved external modules (default on)")
    p_scan.add_argument("--no-auto-stubs", dest="auto_stubs", action="store_false")
    p_scan.add_argument("--stub-on-failure", action="store_true", default=True,
                        help="Generate fallback stub .mod if a module fails Flang compilation")
    p_scan.add_argument("--bytecode", action="store_true", default=True,
                        help="Emit compact MLIR bytecode via fua-opt/fir-opt (default on)")
    p_scan.add_argument("--no-bytecode", dest="bytecode", action="store_false",
                        help="Emit textual HLFIR instead of MLIR bytecode")
    p_scan.add_argument("--fua-opt", help="Path to fua-opt or fir-opt for bytecode emission")
    p_scan.add_argument("--keep-included", action="store_true",
                        help="Do not skip Fortran files that are INCLUDEd by another unit")
    p_scan.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 4)
    p_scan.add_argument("-q", "--quiet", action="store_true")
    p_scan.set_defaults(func=cmd_scan)

    p_wrap = sub.add_parser("wrap", help="Wrap a build command via FC=fc_wrapper.py")
    p_wrap.add_argument("--out-dir", required=True)
    p_wrap.add_argument("--flang-root")
    p_wrap.add_argument("--project-name")
    p_wrap.add_argument("--real-fc", help="Underlying Fortran compiler to forward to")
    p_wrap.add_argument("build_cmd", nargs=argparse.REMAINDER)
    p_wrap.set_defaults(func=cmd_wrap)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
