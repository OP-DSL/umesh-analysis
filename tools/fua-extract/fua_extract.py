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
    extract_module_interface_stub,
    extract_module_spec_stub,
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


def extract_local_flang_errors(stderr: str, max_items: int = 4) -> list[str]:
    """Extract readable local Flang error lines WITH real symbol names and line numbers
    (for local developer terminal/logs only; never emitted into redacted_diagnostics)."""
    errors: list[str] = []
    seen: set[str] = set()
    for line in stderr.splitlines():
        m = re.search(r":(\d+):\d+:\s*error:\s*(.+)$", line)
        if not m:
            continue
        entry = f"L{m.group(1)}: {m.group(2).strip()}"
        if entry not in seen:
            seen.add(entry)
            errors.append(entry)
            if len(errors) >= max_items:
                break
    if not errors:
        for line in stderr.splitlines():
            m = re.search(r"\berror:\s*(.+)$", line)
            if not m:
                continue
            entry = m.group(1).strip()
            if entry not in seen:
                seen.add(entry)
                errors.append(entry)
                if len(errors) >= max_items:
                    break
    return errors


RE_LOGICAL_CMP_ERR = re.compile(
    r"^(.+?):(\d+):(\d+):\s*error:\s*LOGICAL operands must be compared using \.EQV\. or \.NEQV\.",
    re.MULTILINE,
)
RE_CPP_HASH_ERROR = re.compile(r"^(.+?):(\d+):\d+:\s*error:\s*#\s*error\b", re.MULTILINE)
RE_DATE_AND_TIME_ERR = re.compile(
    r"^(.+?):(\d+):\d+:\s*error:\s*VALUES= argument to DATE_AND_TIME must have at least 8 elements",
    re.MULTILINE,
)
RE_REAL_TO_INT_ERR = re.compile(
    r"^(.+?):(\d+):(\d+):\s*error:\s*Must have INTEGER type, but is REAL\(\d+\)\s*$"
)
RE_DEFINABLE_INT_SPEC = re.compile(
    r"\b(?:stat|iostat|size|exitstat|cmdstat|newunit|number|nextrec|count|count_rate|count_max)\s*=$",
    re.IGNORECASE,
)
RE_CMP_OP = re.compile(r"(==|/=|\.(?:eq|ne)\.)", re.IGNORECASE)
RE_CALL_DATE_AND_TIME = re.compile(r"\bcall\s+date_and_time\s*\(", re.IGNORECASE)


def _find_code_end_before_comment(line: str) -> int:
    in_s = False
    in_d = False
    for idx, ch in enumerate(line):
        if ch == "'" and not in_d:
            in_s = not in_s
        elif ch == '"' and not in_s:
            in_d = not in_d
        elif ch == "!" and not in_s and not in_d:
            return idx
    return len(line)


def _replace_logical_cmp_on_line(line: str, col_1based: int) -> tuple[str, bool]:
    """Surgically replace the ==/.eq. or /=/.ne. operator for a Flang-reported LOGICAL comparison.

    Flang reports `col_1based` at the start of the LHS operand (e.g. `a` in `a == .true.`),
    so we search forward from `col0` tracking parenthesis depth to find the first top-level
    comparison operator belonging to that expression (skipping nested comparisons such as
    `(i == 1) == flag`), falling back to the nearest operator if macro expansion shifted cols.
    """
    code_end = _find_code_end_before_comment(line)
    in_s = False
    in_d = False
    outside = [False] * code_end
    for idx in range(code_end):
        ch = line[idx]
        if ch == "'" and not in_d:
            in_s = not in_s
        elif ch == '"' and not in_s:
            in_d = not in_d
        elif not in_s and not in_d:
            outside[idx] = True

    matches: list[re.Match[str]] = []
    for m in RE_CMP_OP.finditer(line, 0, code_end):
        if all(outside[pos] for pos in range(m.start(), m.end())):
            matches.append(m)
    if not matches:
        return line, False

    col0 = max(0, min(col_1based - 1, code_end))
    # Compute parenthesis depth relative to col0 for positions >= col0.
    depth_at: dict[int, int] = {}
    depth = 0
    for idx in range(col0, code_end):
        depth_at[idx] = depth
        if outside[idx]:
            if line[idx] == "(":
                depth += 1
            elif line[idx] == ")":
                depth = max(0, depth - 1)

    forward_top = [m for m in matches if m.start() >= col0 and depth_at.get(m.start(), 0) == 0]
    forward_any = [m for m in matches if m.start() >= col0]
    if forward_top:
        best = forward_top[0]
    elif forward_any:
        best = forward_any[0]
    else:
        best = min(
            matches,
            key=lambda m: min(abs(m.start() - col0), abs(m.end() - col0)),
        )

    op = best.group(1).lower()
    repl = " .eqv. " if op in ("==", ".eq.") else " .neqv. "
    new_line = line[: best.start()] + repl + line[best.end() :]
    return new_line, True


def _skip_date_and_time_at_line(out: list[str], err_idx: int) -> bool:
    """Replace an invalid `call date_and_time(...)` statement spanning `err_idx` with `continue`."""
    # Walk backward across & continuations to find the start of the call statement.
    start = err_idx
    while start > 0:
        if RE_CALL_DATE_AND_TIME.search(out[start][: _find_code_end_before_comment(out[start])]):
            break
        prev_code = out[start - 1][: _find_code_end_before_comment(out[start - 1])].rstrip()
        if prev_code.endswith("&"):
            start -= 1
        else:
            break

    code_end = _find_code_end_before_comment(out[start])
    m = RE_CALL_DATE_AND_TIME.search(out[start][:code_end])
    if not m:
        return False

    # Walk forward across & continuations belonging to this statement.
    end = start
    while end + 1 < len(out):
        cur_code = out[end][: _find_code_end_before_comment(out[end])].rstrip()
        if cur_code.endswith("&"):
            end += 1
        else:
            break

    prefix = out[start][: m.start()]
    out[start] = f"{prefix}continue ! [fua-extract lenient] skipped short DATE_AND_TIME(VALUES=...)"
    for k in range(start + 1, end + 1):
        out[k] = f"! [fua-extract lenient] {out[k]}"
    return True


def _matches_target_file(err_path: str, target_source: Path | None) -> bool:
    if target_source is None:
        return True
    ep = err_path.strip()
    if ep == str(target_source):
        return True
    try:
        return Path(ep).resolve() == target_source.resolve()
    except OSError:
        return Path(ep).name == target_source.name


def _extract_real_to_int_spans(
    stderr: str, target_source: Path | None
) -> dict[int, list[tuple[int, str]]]:
    """Parse Flang 3-line diagnostics for `Must have INTEGER type, but is REAL(...)`
    into {1_based_line: [(1_based_col, underlined_expr_text), ...]}."""
    hits: dict[int, list[tuple[int, str]]] = {}
    err_lines = stderr.splitlines()
    i = 0
    while i < len(err_lines):
        m = RE_REAL_TO_INT_ERR.match(err_lines[i])
        if m and _matches_target_file(m.group(1), target_source):
            ln = int(m.group(2))
            col = int(m.group(3))
            expr_text = ""
            if i + 2 < len(err_lines) and "^" in err_lines[i + 2]:
                snippet = err_lines[i + 1]
                carets = err_lines[i + 2]
                c_start = carets.find("^")
                c_end = carets.rfind("^") + 1
                if 0 <= c_start < c_end <= len(snippet):
                    expr_text = snippet[c_start:c_end]
            if expr_text.strip():
                hits.setdefault(ln, []).append((col, expr_text))
            i += 3
            continue
        i += 1
    return hits


def apply_lenient_flang_fixups(
    lines: list[str], stderr: str, target_source: Path | None = None
) -> tuple[list[str], list[str]]:
    """Apply surgical, Flang-line:col-pinpointed legacy compatibility fixups to an in-memory
    copy of a failed Fortran source file (never modifies the original source tree):
      - LOGICAL ==/.eq. -> .eqv. and /=/.ne. -> .neqv. (Intel/legacy extension)
      - #error directives triggered by unset vendor/platform preprocessor macros
      - CALL DATE_AND_TIME(VALUES=...) with static array size < 8 (legacy vendor laxness)
      - Implicit REAL->INTEGER conversions (`Must have INTEGER type, but is REAL(...)`) -> `int(...)`
    """
    applied: list[str] = []
    out = list(lines)

    # 1. Comment out offending #error lines in target_source
    hash_err_lines = sorted(
        {
            int(m.group(2))
            for m in RE_CPP_HASH_ERROR.finditer(stderr)
            if _matches_target_file(m.group(1), target_source)
        }
    )
    for ln in hash_err_lines:
        idx = ln - 1
        if 0 <= idx < len(out) and re.match(r"^\s*#\s*error\b", out[idx], re.IGNORECASE):
            out[idx] = f"! [fua-extract lenient] ignored: {out[idx].strip()}"
            if "ignore_cpp_error" not in applied:
                applied.append("ignore_cpp_error")

    # 2. Replace LOGICAL == / /= comparisons at Flang's exact line:col (right-to-left per line)
    by_line: dict[int, list[int]] = {}
    for m in RE_LOGICAL_CMP_ERR.finditer(stderr):
        if _matches_target_file(m.group(1), target_source):
            by_line.setdefault(int(m.group(2)), []).append(int(m.group(3)))

    for ln, cols in by_line.items():
        idx = ln - 1
        if not (0 <= idx < len(out)):
            continue
        for col in sorted(set(cols), reverse=True):
            updated, changed = _replace_logical_cmp_on_line(out[idx], col)
            if changed:
                out[idx] = updated
                if "logical_eqv" not in applied:
                    applied.append("logical_eqv")
            elif idx + 1 < len(out) and out[idx][: _find_code_end_before_comment(out[idx])].rstrip().endswith("&"):
                # Operator may lie on the immediately continued line
                updated2, changed2 = _replace_logical_cmp_on_line(out[idx + 1], 1)
                if changed2:
                    out[idx + 1] = updated2
                    if "logical_eqv" not in applied:
                        applied.append("logical_eqv")

    # 3. Skip invalid short-buffer CALL DATE_AND_TIME(VALUES=...)
    dt_lines = sorted(
        {
            int(m.group(2))
            for m in RE_DATE_AND_TIME_ERR.finditer(stderr)
            if _matches_target_file(m.group(1), target_source)
        }
    )
    for ln in dt_lines:
        idx = ln - 1
        if 0 <= idx < len(out) and _skip_date_and_time_at_line(out, idx):
            if "ignore_short_date_and_time" not in applied:
                applied.append("ignore_short_date_and_time")

    # 4. Wrap implicit REAL->INTEGER expressions (subscripts/allocate bounds) in `int(...)`
    real_int_hits = _extract_real_to_int_spans(stderr, target_source)
    for ln, spans in real_int_hits.items():
        idx = ln - 1
        if not (0 <= idx < len(out)):
            continue
        last_start = len(out[idx]) + 1
        for col, expr_text in sorted(set(spans), key=lambda t: t[0], reverse=True):
            col0 = col - 1
            end0 = col0 + len(expr_text)
            if col0 < 0 or end0 > len(out[idx]) or end0 > last_start:
                continue
            if out[idx][col0:end0] != expr_text:
                continue
            if "&" in expr_text or expr_text.count("(") != expr_text.count(")"):
                continue
            if RE_DEFINABLE_INT_SPEC.search(out[idx][:col0].rstrip()):
                continue
            out[idx] = out[idx][:col0] + f"int({expr_text})" + out[idx][end0:]
            last_start = col0
            if "real_to_int" not in applied:
                applied.append("real_to_int")

    return out, applied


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
    orig_source_dir: Path | None = None,
    write_mod_dir: Path | None = None,
) -> tuple[bool, str]:
    out_hlfir.parent.mkdir(parents=True, exist_ok=True)
    effective_mod_dir = write_mod_dir or mod_dir
    effective_mod_dir.mkdir(parents=True, exist_ok=True)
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
        str(effective_mod_dir),
        "-I",
        str(mod_dir),
    ]
    if effective_mod_dir != mod_dir:
        cmd.extend(["-I", str(effective_mod_dir)])
    if orig_source_dir and orig_source_dir != source.parent:
        cmd.extend(["-I", str(orig_source_dir)])
    cmd.extend(["-I", str(source.parent)])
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
    log_dir = out_dir / "logs"
    compat_dir = out_dir / "compat_src"
    for d in (out_dir, hlfir_dir, mod_dir, stub_dir, log_dir, compat_dir):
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
        sys.stderr.write(
            "warning: duplicate module definitions detected "
            "(pass --exclude <file> to select the active file):\n"
        )
        for mod, files in sorted(dag.duplicate_modules.items()):
            sys.stderr.write(f"  module {mod}: {', '.join(files)}\n")

    # Units that re-define a module whose primary provider is another file write .mod files
    # into a private scratch directory so parallel compilation never races on mods/<mod>.mod.
    secondary_dup_rels: set[str] = set()
    for mod, files in dag.duplicate_modules.items():
        primary = dag.module_to_unit.get(mod)
        primary_rel = primary.rel_path if primary else ""
        for f_rel in files:
            if f_rel != primary_rel:
                secondary_dup_rels.add(f_rel)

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
        unit_write_mod_dir = (
            out_dir / "dup_mods" / safe_stem if unit.rel_path in secondary_dup_rels else mod_dir
        )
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
            write_mod_dir=unit_write_mod_dir,
        )

        # Optional surgical lenient retry for legacy Fortran extensions (never touches src_dir):
        #   - LOGICAL ==/.eq. -> .eqv., /=/.ne. -> .neqv.
        #   - #error directives from unset vendor/license/platform macros
        #   - CALL DATE_AND_TIME(VALUES=...) with array size < 8
        compat_fixups: list[str] = []
        if not ok and args.lenient_retry:
            try:
                cur_lines = unit.path.read_text(encoding="utf-8", errors="replace").splitlines()
            except OSError:
                cur_lines = []
            if cur_lines:
                scratch_src = compat_dir / f"{safe_stem}{unit.path.suffix}"
                cur_src = unit.path
                for _attempt in range(6):
                    new_lines, applied = apply_lenient_flang_fixups(
                        cur_lines, stderr, target_source=cur_src
                    )
                    if not applied:
                        break
                    for tag in applied:
                        if tag not in compat_fixups:
                            compat_fixups.append(tag)
                    cur_lines = new_lines
                    scratch_src.write_text("\n".join(cur_lines) + "\n", encoding="utf-8")
                    cur_src = scratch_src
                    ok, stderr = run_flang_hlfir(
                        flang_bin=flang_bin,
                        intrinsic_dir=intrinsic_dir,
                        mod_dir=mod_dir,
                        include_dirs=include_dirs,
                        defines=args.define,
                        extra_flags=args.flang_flag,
                        source=scratch_src,
                        out_hlfir=out_hlfir,
                        preprocessed=unit.preprocessed,
                        emit_bytecode=args.bytecode,
                        fir_opt_bin=fir_opt_bin,
                        orig_source_dir=unit.path.parent,
                        write_mod_dir=unit_write_mod_dir,
                    )
                    if ok:
                        break

        final_artifact = (
            out_hlfir.with_suffix(".hlfir.mlirbc")
            if (args.bytecode and out_hlfir.with_suffix(".hlfir.mlirbc").is_file())
            else out_hlfir
        )

        log_path_str = ""
        if not ok:
            err_log = log_dir / f"{safe_stem}.err.log"
            err_log.write_text(stderr, encoding="utf-8")
            log_path_str = str(err_log)

        if not ok and args.stub_on_failure and unit.defines and unit.rel_path not in secondary_dup_rels:
            # Synthesize fallback stub .mod for failed modules so dependents still compile.
            # Strategy 1: Keep full spec (including derived types WITH type-bound procedures and
            #             generic interfaces) + body-stripped CONTAINS module procedure stubs.
            # Strategy 2: Keep spec part without type-bound procedures + `external ::` decls.
            # Strategy 3: Synthesize typed stub from downstream USE imports + parsed `type ::` names.
            for mod in unit.defines:
                fb_ok = False
                iface_src = extract_module_interface_stub(mod, unit.path)
                if iface_src:
                    iface_path = stub_dir / f"fallback_iface_{mod}{unit.path.suffix}"
                    iface_path.write_text(iface_src, encoding="utf-8")
                    fb_ok, _ = run_flang_hlfir(
                        flang_bin,
                        intrinsic_dir,
                        mod_dir,
                        include_dirs,
                        args.define,
                        args.flang_flag,
                        iface_path,
                        stub_dir / f"fallback_iface_{mod}.stub.hlfir",
                        preprocessed=unit.preprocessed,
                        orig_source_dir=unit.path.parent,
                    )
                if not fb_ok:
                    spec_src = extract_module_spec_stub(mod, unit.path)
                    if spec_src:
                        spec_path = stub_dir / f"fallback_spec_{mod}{unit.path.suffix}"
                        spec_path.write_text(spec_src, encoding="utf-8")
                        fb_ok, _ = run_flang_hlfir(
                            flang_bin,
                            intrinsic_dir,
                            mod_dir,
                            include_dirs,
                            args.define,
                            args.flang_flag,
                            spec_path,
                            stub_dir / f"fallback_spec_{mod}.stub.hlfir",
                            preprocessed=unit.preprocessed,
                            orig_source_dir=unit.path.parent,
                        )
                if not fb_ok:
                    fb_stub = generate_module_stub(
                        mod, set(), unit_infos, stub_dir, failed_source=unit.path
                    )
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

        local_errs = extract_local_flang_errors(stderr) if not ok else []
        return {
            "unit_id": uid,
            "source_path": str(unit.path),
            "rel_path": unit.rel_path,
            "hlfir_path": str(final_artifact) if ok else "",
            "modules_defined": unit.defines,
            "modules_used": [u.module for u in unit.uses if not u.intrinsic],
            "status": "ok" if ok else "failed",
            "compat_fixups": compat_fixups,
            "log_path": log_path_str,
            "local_errors": local_errs,
            "error_summary": stderr.splitlines()[:8] if not ok else [],
            "sanitized_errors": sanitize_flang_stderr(stderr) if not ok else [],
        }

    fixed_via_lenient = 0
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
                    if rec["compat_fixups"]:
                        fixed_via_lenient += 1
                        if not args.quiet:
                            print(
                                f"[fua-extract] OK (lenient: {','.join(rec['compat_fixups'])}) "
                                f"{rec['rel_path']}"
                            )
                else:
                    failed += 1
                    if not args.quiet:
                        if args.redact_stderr:
                            summary_str = "; ".join(rec["sanitized_errors"][:2]) or "flang error"
                            sys.stderr.write(f"[fua-extract] FAILED {rec['rel_path']}: {summary_str}\n")
                        else:
                            summary_str = "; ".join(rec["local_errors"][:2]) or (
                                "; ".join(rec["sanitized_errors"][:2]) or "flang error"
                            )
                            log_hint = f" (log: {rec['log_path']})" if rec["log_path"] else ""
                            sys.stderr.write(
                                f"[fua-extract] FAILED {rec['rel_path']}: {summary_str}{log_hint}\n"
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
            "lenient_fixed": fixed_via_lenient,
            "stubbed_modules": len(generated_stubs),
        },
    }

    manifest_path = out_dir / "project.fua.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    lenient_note = f", {fixed_via_lenient} lenient-fixed" if fixed_via_lenient else ""
    print(
        f"[fua-extract] Extracted {succeeded}/{len(manifest_units)} units "
        f"({failed} failed{lenient_note}, {len(generated_stubs)} external stubs) -> {manifest_path}"
    )
    if failed > 0 and not args.quiet:
        print(f"[fua-extract] Full Flang stderr logs saved under {log_dir}")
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
    p_scan.add_argument("--lenient-retry", action="store_true", default=True,
                        help="Retry failed files with surgical legacy Fortran fixups (LOGICAL ==/.eqv., #error, short DATE_AND_TIME, implicit REAL->INT) on temp copies (default on)")
    p_scan.add_argument("--strict-flang", dest="lenient_retry", action="store_false",
                        help="Disable lenient legacy compatibility retry")
    p_scan.add_argument("--redact-stderr", action="store_true",
                        help="Print redacted <ID>/<STR> diagnostics to local terminal instead of real Flang errors")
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
