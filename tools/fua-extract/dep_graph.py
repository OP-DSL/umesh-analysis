#!/usr/bin/env python3
"""Fortran MODULE/USE/INCLUDE scanner and topological DAG builder."""

from __future__ import annotations

import os
import re
from collections import defaultdict, deque
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterable

INTRINSIC_MODULES = {
    "iso_c_binding",
    "iso_fortran_env",
    "ieee_arithmetic",
    "ieee_exceptions",
    "ieee_features",
}

FORTRAN_EXTS = {".f90", ".F90", ".f95", ".F95", ".f03", ".F03", ".f08", ".F08"}
PREPROCESSED_EXTS = {".F90", ".F95", ".F03", ".F08", ".F", ".F77"}

RE_IFDEF = re.compile(r"^\s*#\s*ifdef\s+([A-Za-z_]\w*)", re.IGNORECASE)
RE_IFNDEF = re.compile(r"^\s*#\s*ifndef\s+([A-Za-z_]\w*)", re.IGNORECASE)
RE_IF_DEFINED = re.compile(
    r"^\s*#\s*if\s+(!\s*)?defined\s*\(?\s*([A-Za-z_]\w*)\s*\)?", re.IGNORECASE
)
RE_ELIF = re.compile(r"^\s*#\s*elif\b", re.IGNORECASE)
RE_ELSE = re.compile(r"^\s*#\s*else\b", re.IGNORECASE)
RE_ENDIF = re.compile(r"^\s*#\s*endif\b", re.IGNORECASE)

RE_MODULE = re.compile(
    r"^\s*module\s+(?!procedure\b|subroutine\b|function\b|pure\b|impure\b|elemental\b|recursive\b)([A-Za-z_]\w*)\b",
    re.IGNORECASE,
)
RE_SUBMODULE = re.compile(
    r"^\s*submodule\s*\(\s*([A-Za-z_]\w*)(?:\s*:\s*([A-Za-z_]\w*))?\s*\)\s*([A-Za-z_]\w*)\b",
    re.IGNORECASE,
)
RE_USE = re.compile(
    r"^\s*use\s*(?:,\s*(intrinsic|non_intrinsic)\s*)?(?:::\s*)?([A-Za-z_]\w*)\b(.*)",
    re.IGNORECASE,
)
RE_INCLUDE = re.compile(
    r"""^\s*(?:#\s*)?include\s+['"<]([^'">]+)['">]""", re.IGNORECASE
)
RE_CPP_DIRECTIVE = re.compile(
    r"^\s*#\s*(?:include|define|ifdef|ifndef|if\s+!?\s*defined)\b", re.IGNORECASE
)


@dataclass
class UseImport:
    module: str
    intrinsic: bool
    only_symbols: list[str] = field(default_factory=list)


@dataclass
class SourceUnitInfo:
    path: Path
    rel_path: str
    preprocessed: bool
    defines: list[str] = field(default_factory=list)
    uses: list[UseImport] = field(default_factory=list)
    includes: list[str] = field(default_factory=list)


def strip_fortran_comment(line: str) -> str:
    """Strip trailing ! comment outside string quotes."""
    in_single = False
    in_double = False
    for idx, ch in enumerate(line):
        if ch == "'" and not in_double:
            in_single = not in_single
        elif ch == '"' and not in_single:
            in_double = not in_double
        elif ch == "!" and not in_single and not in_double:
            return line[:idx]
    return line


def active_lines_after_simple_cpp(text: str, defines: set[str], apply_cpp: bool) -> list[str]:
    """Filter simple #ifdef/#ifndef/#else/#endif blocks when preprocessing is active."""
    raw_lines = text.splitlines()
    if not apply_cpp:
        return raw_lines

    out: list[str] = []
    # Stack entries: (parent_active, this_branch_active, any_branch_taken)
    stack: list[tuple[bool, bool, bool]] = []

    def is_active() -> bool:
        return all(entry[1] for entry in stack)

    for line in raw_lines:
        if m := RE_IFDEF.match(line):
            parent = is_active()
            cond = m.group(1) in defines
            stack.append((parent, parent and cond, cond))
            continue
        if m := RE_IFNDEF.match(line):
            parent = is_active()
            cond = m.group(1) not in defines
            stack.append((parent, parent and cond, cond))
            continue
        if m := RE_IF_DEFINED.match(line):
            parent = is_active()
            neg = bool(m.group(1))
            cond = (m.group(2) in defines) ^ neg
            stack.append((parent, parent and cond, cond))
            continue
        if RE_ELIF.match(line):
            if stack:
                parent, _, taken = stack.pop()
                # Conservative: treat complex #elif as active if no branch taken yet
                stack.append((parent, parent and not taken, True))
            continue
        if RE_ELSE.match(line):
            if stack:
                parent, _, taken = stack.pop()
                stack.append((parent, parent and not taken, True))
            continue
        if RE_ENDIF.match(line):
            if stack:
                stack.pop()
            continue

        if is_active():
            out.append(line)
    return out


def join_free_form_continuations(lines: list[str]) -> list[str]:
    """Join free-form Fortran & continuations into logical statements."""
    logical: list[str] = []
    buf = ""
    for raw in lines:
        stripped = strip_fortran_comment(raw).rstrip()
        if not stripped:
            continue
        if buf:
            cont = stripped.lstrip()
            if cont.startswith("&"):
                cont = cont[1:]
            buf += " " + cont
        else:
            buf = stripped
        if buf.rstrip().endswith("&"):
            buf = buf.rstrip()[:-1]
        else:
            logical.append(buf)
            buf = ""
    if buf:
        logical.append(buf)
    return logical


_RE_NAME = r"([A-Za-z_]\w*)"
_RE_TYPE_SPEC = (
    r"(?:integer|real|logical|complex|character|double\s*precision|double\s*complex|byte"
    r"|type\s*\([^)]*\)|class\s*\([^)]*\)|procedure\s*\([^)]*\))"
)
RE_DECL_UNIT_NAME = re.compile(
    r"^\s*(?:(?:pure|impure|elemental|recursive|non_recursive|module)\s+)*"
    rf"(?:{_RE_TYPE_SPEC}(?:\s*\*\s*\d+|\s*\([^)]*\))?\s+)?"
    rf"(?:program|subroutine|function|entry|interface|block\s*data)\s+{_RE_NAME}",
    re.IGNORECASE,
)
RE_DECL_MODULE_NAME = re.compile(
    rf"^\s*(?:module(?!\s+(?:procedure|subroutine|function)\b)|submodule\s*\([^)]*\))\s+{_RE_NAME}",
    re.IGNORECASE,
)
RE_DECL_TYPE_NAME = re.compile(
    rf"^\s*type\s*(?:,[^:]*::|::|\s)\s*{_RE_NAME}\s*(?:\(|$)", re.IGNORECASE
)
RE_DECL_ENTITIES = re.compile(
    rf"^\s*(?:{_RE_TYPE_SPEC}|dimension|parameter|allocatable|pointer|target|external"
    r"|intrinsic|save|namelist\s*/[^/]*/)[^:]*::(.*)$",
    re.IGNORECASE,
)
RE_DECL_COMMON = re.compile(r"\b(?:common|namelist)\s*/\s*([A-Za-z_]\w*)\s*/", re.IGNORECASE)
RE_DECL_ASSOC = re.compile(rf"=>\s*{_RE_NAME}")


def _split_top_level_commas(text: str) -> list[str]:
    items: list[str] = []
    depth = 0
    cur = []
    for ch in text:
        if ch in "([":
            depth += 1
        elif ch in ")]":
            depth = max(0, depth - 1)
        if ch == "," and depth == 0:
            items.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
    items.append("".join(cur))
    return items


def scan_declared_names(path: Path) -> list[str]:
    """Best-effort list of identifiers DECLARED in a Fortran source file (program units,
    procedures, derived types, declared entities, common/namelist blocks, procedure
    bindings). Used for units Flang failed to compile, so the redaction auditor still
    knows their proprietary names even though no HLFIR exists for them.
    Deliberately over-approximate: every preprocessor branch is scanned."""
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return []
    stmts = join_free_form_continuations(
        [ln for ln in text.splitlines() if not ln.lstrip().startswith("#")]
    )
    names: set[str] = set()
    for stmt in stmts:
        for rx in (RE_DECL_UNIT_NAME, RE_DECL_MODULE_NAME, RE_DECL_TYPE_NAME):
            if m := rx.match(stmt):
                names.add(m.group(1).lower())
        for m in RE_DECL_COMMON.finditer(stmt):
            names.add(m.group(1).lower())
        if m := RE_DECL_ENTITIES.match(stmt):
            for ent in _split_top_level_commas(m.group(1)):
                if em := re.match(rf"\s*{_RE_NAME}", ent):
                    names.add(em.group(1).lower())
                for am in RE_DECL_ASSOC.finditer(ent):
                    names.add(am.group(1).lower())
    return sorted(names)


def scan_source_file(
    path: Path, root: Path, defines: set[str], force_cpp: bool = False
) -> SourceUnitInfo:
    text = path.read_text(encoding="utf-8", errors="replace")
    preprocessed = force_cpp or (path.suffix in PREPROCESSED_EXTS)
    if not preprocessed:
        for raw_ln in text.splitlines():
            if RE_CPP_DIRECTIVE.match(raw_ln):
                preprocessed = True
                break
    lines = active_lines_after_simple_cpp(text, defines, preprocessed)
    stmts = join_free_form_continuations(lines)

    info = SourceUnitInfo(
        path=path.resolve(),
        rel_path=str(path.resolve().relative_to(root.resolve())),
        preprocessed=preprocessed,
    )

    seen_defines: set[str] = set()
    seen_uses: dict[str, UseImport] = {}

    for stmt in stmts:
        if m := RE_MODULE.match(stmt):
            mod = m.group(1).lower()
            if mod not in seen_defines:
                seen_defines.add(mod)
                info.defines.append(mod)
        elif m := RE_SUBMODULE.match(stmt):
            parent = m.group(1).lower()
            ancestor = m.group(2).lower() if m.group(2) else None
            sub = m.group(3).lower()
            if sub not in seen_defines:
                seen_defines.add(sub)
                info.defines.append(sub)
            for dep in (parent, ancestor):
                if dep and dep not in seen_uses:
                    seen_uses[dep] = UseImport(module=dep, intrinsic=False)
        elif m := RE_USE.match(stmt):
            nature = (m.group(1) or "").lower()
            mod = m.group(2).lower()
            rest = m.group(3) or ""
            is_intrinsic = nature == "intrinsic" or mod in INTRINSIC_MODULES
            only_syms: list[str] = []
            only_match = re.search(r"\bonly\s*:(.*)", rest, re.IGNORECASE)
            if only_match:
                for item in only_match.group(1).split(","):
                    item = item.strip()
                    if not item:
                        continue
                    if "=>" in item:
                        _, rhs = item.split("=>", 1)
                        sym = rhs.strip().lower()
                    else:
                        sym = item.strip().lower()
                    if sym and re.match(r"^[a-z_]\w*$", sym):
                        only_syms.append(sym)
            if mod in seen_uses:
                seen_uses[mod].only_symbols.extend(only_syms)
            else:
                seen_uses[mod] = UseImport(
                    module=mod, intrinsic=is_intrinsic, only_symbols=only_syms
                )
        elif m := RE_INCLUDE.match(stmt):
            info.includes.append(m.group(1))

    info.uses = list(seen_uses.values())
    return info


def discover_sources(
    src_dir: Path,
    excludes: Iterable[str] = (),
    include_fixed: bool = False,
) -> list[Path]:
    exts = set(FORTRAN_EXTS)
    if include_fixed:
        exts.update({".f", ".F", ".f77", ".F77"})

    exclude_patterns = list(excludes)
    skip_dirs = {".git", ".svn", ".hg", "__pycache__"}

    def is_excluded(path: Path, rel: str) -> bool:
        return any(
            path.match(pat) or Path(rel).match(pat) or pat in rel
            for pat in exclude_patterns
        )

    found: list[Path] = []
    for root_str, dirnames, filenames in os.walk(src_dir):
        root_path = Path(root_str)
        # Prune VCS and excluded directories before descending (avoids walking huge build/data trees)
        kept_dirs: list[str] = []
        for d in sorted(dirnames):
            if d in skip_dirs:
                continue
            dp = root_path / d
            drel = str(dp.relative_to(src_dir))
            if is_excluded(dp, drel):
                continue
            kept_dirs.append(d)
        dirnames[:] = kept_dirs

        for fname in sorted(filenames):
            path = root_path / fname
            if path.suffix not in exts:
                continue
            rel = str(path.relative_to(src_dir))
            if is_excluded(path, rel):
                continue
            found.append(path)
    return found


def _scan_header_uses_and_includes(
    header_path: Path, defines: set[str]
) -> tuple[list[UseImport], list[str]]:
    """Extract USE imports and nested INCLUDE/#include targets from a header/include file."""
    try:
        text = header_path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return [], []
    lines = active_lines_after_simple_cpp(text, defines, apply_cpp=True)
    stmts = join_free_form_continuations(lines)
    seen_uses: dict[str, UseImport] = {}
    includes: list[str] = []
    seen_inc: set[str] = set()
    for stmt in stmts:
        if m := RE_USE.match(stmt):
            nature = (m.group(1) or "").lower()
            mod = m.group(2).lower()
            rest = m.group(3) or ""
            is_intrinsic = nature == "intrinsic" or mod in INTRINSIC_MODULES
            only_syms: list[str] = []
            only_match = re.search(r"\bonly\s*:(.*)", rest, re.IGNORECASE)
            if only_match:
                for item in only_match.group(1).split(","):
                    item = item.strip()
                    if not item:
                        continue
                    if "=>" in item:
                        _, rhs = item.split("=>", 1)
                        sym = rhs.strip().lower()
                    else:
                        sym = item.strip().lower()
                    if sym and re.match(r"^[a-z_]\w*$", sym):
                        only_syms.append(sym)
            if mod in seen_uses:
                seen_uses[mod].only_symbols.extend(only_syms)
            else:
                seen_uses[mod] = UseImport(
                    module=mod, intrinsic=is_intrinsic, only_symbols=only_syms
                )
        elif m := RE_INCLUDE.match(stmt):
            inc = m.group(1)
            if inc not in seen_inc:
                seen_inc.add(inc)
                includes.append(inc)
    # Also pick up any raw #include targets across inactive #ifdef branches so real
    # in-tree include dirs are still discovered when macros come from headers.
    for raw_ln in text.splitlines():
        if m := RE_INCLUDE.match(raw_ln):
            inc = m.group(1)
            if inc not in seen_inc:
                seen_inc.add(inc)
                includes.append(inc)
    return list(seen_uses.values()), includes


def discover_in_tree_include_dirs(
    src_dir: Path,
    units: list[SourceUnitInfo],
    user_include_dirs: Iterable[Path] = (),
    defines: set[str] | None = None,
    excludes: Iterable[str] = (),
) -> tuple[list[Path], dict[str, list[Path]]]:
    """Auto-discover directories inside `src_dir` that satisfy `#include`/`INCLUDE`
    directives not already found in `unit.path.parent` or `user_include_dirs`.

    Also transitively scans resolved headers for nested `#include`s and `USE`
    imports, merging discovered `USE`s into each parent `SourceUnitInfo` so the
    module dependency DAG orders modules used inside `.h`/`.inc` files correctly.

    Returns (global_auto_dirs, per_unit_dirs_by_rel_path).
    """
    src_root = src_dir.resolve()
    u_inc_dirs = [Path(d).resolve() for d in user_include_dirs]
    def_set = defines or set()
    exclude_patterns = list(excludes)
    skip_dirs = {".git", ".svn", ".hg", "__pycache__"}

    def is_excluded(path: Path, rel: str) -> bool:
        return any(
            path.match(pat) or Path(rel).match(pat) or pat in rel
            for pat in exclude_patterns
        )

    files_by_name: dict[str, list[Path]] = defaultdict(list)
    for root_str, dirnames, filenames in os.walk(src_root):
        root_path = Path(root_str)
        kept_dirs: list[str] = []
        for d in sorted(dirnames):
            if d in skip_dirs:
                continue
            dp = root_path / d
            drel = str(dp.relative_to(src_root))
            if is_excluded(dp, drel):
                continue
            kept_dirs.append(d)
        dirnames[:] = kept_dirs
        for fname in sorted(filenames):
            fp = root_path / fname
            rel = str(fp.relative_to(src_root))
            if is_excluded(fp, rel):
                continue
            files_by_name[fname].append(fp.resolve())

    preferred_dir_names = {"include", "inc", "common", "headers", "header", "shared", "src"}

    def common_prefix_len(a: Path, b: Path) -> int:
        n = 0
        for pa, pb in zip(a.parts, b.parts):
            if pa == pb:
                n += 1
            else:
                break
        return n

    def match_in_tree(inc: str, requester_dir: Path) -> tuple[Path, Path] | None:
        if not inc or "\x00" in inc or inc.startswith("/"):
            return None
        parts = [p for p in inc.split("/") if p not in ("", ".")]
        if not parts or any(p == ".." for p in parts):
            return None
        cands = files_by_name.get(parts[-1])
        if not cands:
            return None
        tail = tuple(parts)
        matched: list[tuple[Path, Path]] = []
        for cand in cands:
            if len(cand.parts) >= len(tail) and cand.parts[-len(tail) :] == tail:
                search_dir = cand.parents[len(tail) - 1]
                try:
                    search_dir.relative_to(src_root)
                except ValueError:
                    continue
                matched.append((cand, search_dir))
        if not matched:
            return None
        # Prefer closest common ancestor to requester_dir, then standard include dir names.
        matched.sort(
            key=lambda item: (
                -common_prefix_len(item[1], requester_dir),
                0 if item[1].name.lower() in preferred_dir_names else 1,
                len(item[1].parts),
                str(item[1]),
            )
        )
        return matched[0]

    header_cache: dict[Path, tuple[list[UseImport], list[str]]] = {}
    global_dirs: list[Path] = []
    global_seen: set[Path] = set(u_inc_dirs)
    per_unit_dirs: dict[str, list[Path]] = {}

    for unit in units:
        # Collect active includes + any raw #include directives across #ifdef branches
        raw_incs: list[str] = list(unit.includes)
        try:
            for ln in unit.path.read_text(encoding="utf-8", errors="replace").splitlines():
                if m := RE_INCLUDE.match(ln):
                    if m.group(1) not in raw_incs:
                        raw_incs.append(m.group(1))
        except OSError:
            pass
        if not raw_incs:
            continue

        unit_dirs: list[Path] = []
        unit_seen: set[Path] = {unit.path.parent.resolve(), *u_inc_dirs}
        existing_uses = {u.module: u for u in unit.uses}
        visited_headers: set[Path] = {unit.path.resolve()}
        queue: deque[tuple[Path, str, int]] = deque(
            (unit.path.parent.resolve(), inc, 0) for inc in raw_incs
        )

        while queue:
            req_dir, inc, depth = queue.popleft()
            if depth > 8 or not inc or "\x00" in inc:
                continue
            resolved: Path | None = None
            # 1. Check requester dir, unit dir, user -I dirs, and already-found unit dirs
            for d in [req_dir, unit.path.parent.resolve(), *u_inc_dirs, *unit_dirs]:
                cand = d / inc
                if cand.is_file():
                    resolved = cand.resolve()
                    break
            # 2. Search anywhere under src_root
            if resolved is None:
                hit = match_in_tree(inc, req_dir)
                if hit is not None:
                    resolved, search_dir = hit
                    if search_dir not in unit_seen:
                        unit_seen.add(search_dir)
                        unit_dirs.append(search_dir)
                    if search_dir not in global_seen:
                        global_seen.add(search_dir)
                        global_dirs.append(search_dir)
            if resolved is None or resolved in visited_headers:
                continue
            visited_headers.add(resolved)
            # Propagate USE imports and nested includes from the resolved header
            if resolved not in header_cache:
                header_cache[resolved] = _scan_header_uses_and_includes(resolved, def_set)
            h_uses, h_incs = header_cache[resolved]
            for use in h_uses:
                if use.module in existing_uses:
                    existing_uses[use.module].only_symbols.extend(use.only_symbols)
                else:
                    merged = UseImport(
                        module=use.module,
                        intrinsic=use.intrinsic,
                        only_symbols=list(use.only_symbols),
                    )
                    existing_uses[use.module] = merged
                    unit.uses.append(merged)
            for n_inc in h_incs:
                queue.append((resolved.parent, n_inc, depth + 1))

        if unit_dirs:
            per_unit_dirs[unit.rel_path] = unit_dirs

    return global_dirs, per_unit_dirs


@dataclass
class DependencyGraph:
    units: list[SourceUnitInfo]
    levels: list[list[SourceUnitInfo]]
    module_to_unit: dict[str, SourceUnitInfo]
    external_modules: dict[str, set[str]]  # mod_name -> imported symbols
    duplicate_modules: dict[str, list[str]]
    cyclic_units: list[SourceUnitInfo]


def filter_included_fragments(
    units: list[SourceUnitInfo], include_dirs: Iterable[Path] = ()
) -> tuple[list[SourceUnitInfo], int]:
    """Drop source files that are included into another Fortran unit via INCLUDE,
    while propagating their USE imports into the parent translation unit."""
    by_path: dict[Path, SourceUnitInfo] = {u.path.resolve(): u for u in units}
    inc_dirs = [Path(d).resolve() for d in include_dirs]

    included_children: dict[Path, set[Path]] = defaultdict(set)
    all_included: set[Path] = set()

    for unit in units:
        u_path = unit.path.resolve()
        for inc in unit.includes:
            candidates = [u_path.parent / inc] + [d / inc for d in inc_dirs]
            for cand in candidates:
                rcand = cand.resolve()
                if rcand in by_path and rcand != u_path:
                    included_children[u_path].add(rcand)
                    all_included.add(rcand)
                    break

    if not all_included:
        return units, 0

    # Propagate transitive USE/DEFINE info from included fragments into parent units.
    def collect_transitive_children(root: Path) -> set[Path]:
        visited: set[Path] = set()
        stack = list(included_children.get(root, ()))
        while stack:
            cur = stack.pop()
            if cur in visited:
                continue
            visited.add(cur)
            stack.extend(included_children.get(cur, ()))
        return visited

    kept: list[SourceUnitInfo] = []
    for unit in units:
        u_path = unit.path.resolve()
        # Keep files that define a top-level MODULE even if referenced elsewhere.
        if u_path in all_included and not unit.defines:
            continue
        existing_uses = {u.module: u for u in unit.uses}
        for child_path in collect_transitive_children(u_path):
            child = by_path[child_path]
            for use in child.uses:
                if use.module in existing_uses:
                    existing_uses[use.module].only_symbols.extend(use.only_symbols)
                else:
                    merged = UseImport(
                        module=use.module,
                        intrinsic=use.intrinsic,
                        only_symbols=list(use.only_symbols),
                    )
                    existing_uses[use.module] = merged
                    unit.uses.append(merged)
        kept.append(unit)

    return kept, len(units) - len(kept)


def build_dependency_graph(units: list[SourceUnitInfo]) -> DependencyGraph:
    module_to_unit: dict[str, SourceUnitInfo] = {}
    duplicate_modules: dict[str, list[str]] = defaultdict(list)

    for unit in units:
        for mod in unit.defines:
            if mod in module_to_unit:
                duplicate_modules[mod].append(unit.rel_path)
            else:
                module_to_unit[mod] = unit
                duplicate_modules[mod].append(unit.rel_path)

    duplicate_modules = {k: v for k, v in duplicate_modules.items() if len(v) > 1}

    external_modules: dict[str, set[str]] = defaultdict(set)
    adj: dict[str, set[str]] = defaultdict(set)
    indeg: dict[str, int] = {u.rel_path: 0 for u in units}
    by_rel = {u.rel_path: u for u in units}

    for unit in units:
        deps: set[str] = set()
        for use in unit.uses:
            if use.intrinsic:
                continue
            if use.module in module_to_unit:
                provider = module_to_unit[use.module]
                if provider.rel_path != unit.rel_path:
                    deps.add(provider.rel_path)
            else:
                external_modules[use.module].update(use.only_symbols)
                external_modules.setdefault(use.module, set())
        for dep_rel in deps:
            adj[dep_rel].add(unit.rel_path)
            indeg[unit.rel_path] += 1

    # Kahn's algorithm grouped by DAG level for parallel compilation.
    levels: list[list[SourceUnitInfo]] = []
    ready = deque(sorted(rel for rel, d in indeg.items() if d == 0))
    scheduled = 0

    while ready:
        level_rels = list(ready)
        ready.clear()
        levels.append([by_rel[r] for r in level_rels])
        scheduled += len(level_rels)
        next_ready: list[str] = []
        for rel in level_rels:
            for nxt in adj[rel]:
                indeg[nxt] -= 1
                if indeg[nxt] == 0:
                    next_ready.append(nxt)
        ready.extend(sorted(next_ready))

    cyclic_units = [
        by_rel[rel] for rel, d in sorted(indeg.items()) if d > 0
    ]
    if cyclic_units:
        # Append cyclic units at the end so compilation still attempts them.
        levels.append(cyclic_units)

    return DependencyGraph(
        units=units,
        levels=levels,
        module_to_unit=module_to_unit,
        external_modules=dict(external_modules),
        duplicate_modules=duplicate_modules,
        cyclic_units=cyclic_units,
    )
