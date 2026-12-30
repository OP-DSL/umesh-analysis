#!/usr/bin/env python3
"""fua-instrument: Guided free-form Fortran source instrumenter for umesh-analysis.

Creates a FULL staged copy of the original source tree (--src -> --out-dir),
installs the self-contained C/Fortran runtime library (`fua_rt/`), and inserts
low-overhead loop-entry/exit, array-pointer/shape, one-shot map-probe, and
procedure-entry/exit hooks into free-form `.f90`/`.F90` files guided by
`codebase_map.json` from `fua-analyze`.

Designed for Intel ifort/ifx and Cray ftn environments (including `-i8`/`-r8`,
OpenMP directives, Cray MPI / PALS / Slurm, and `#ifdef`/`#include` files).
"""

from __future__ import annotations

import argparse
import dataclasses
import fnmatch
import json
import os
import re
import shutil
import stat
import sys
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Set, Tuple


FREE_FORM_EXTS = {".f90", ".F90", ".f95", ".F95", ".f03", ".F03", ".f08", ".F08"}

# Valid local Fortran variable or derived-type component chain (e.g. `x`, `g%x`, `flow%grid%x`)
VALID_LOCAL_EXPR_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*(?:%[A-Za-z_][A-Za-z0-9_]*)*$")

# Fortran preprocessor directive matching
PP_IF_RE = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef)\b")
PP_ELSE_RE = re.compile(r"^\s*#\s*(?:else|elif)\b")
PP_ENDIF_RE = re.compile(r"^\s*#\s*endif\b")
PP_LINE_RE = re.compile(r"^\s*#")

# Directives that attach to a following DO loop or close an OpenMP/OpenACC loop
DIRECTIVE_PREFIX_RE = re.compile(r"^\s*!(?:\$omp|\$acc|dir\$|dec\$|\$\s)", re.IGNORECASE)
DIRECTIVE_END_RE = re.compile(
    r"^\s*!(?:\$omp|\$acc)\s+end\b", re.IGNORECASE
)
DIRECTIVE_STANDALONE_RE = re.compile(
    r"^\s*!(?:\$omp)\s+(?:barrier|flush|taskwait|cancel|cancellation)\b",
    re.IGNORECASE,
)

# Procedure header & terminator regexes (matched against comment/string-stripped code)
PROC_HEADER_RE = re.compile(
    r"^(?P<prefix>(?:(?:pure|impure|recursive|non_recursive|elemental|module|"
    r"integer|real|double\s+precision|complex|logical|character|"
    r"type\s*\([^)]*\)|class\s*\([^)]*\))\s*(?:\([^)]*\)\s*)?)*)"
    r"(?P<kind>subroutine|function|program)\s+(?P<name>[A-Za-z_][A-Za-z0-9_]*)\b",
    re.IGNORECASE,
)
END_PROC_RE = re.compile(
    r"^end\s*(?:(?P<kind>subroutine|function|program)(?:\s+(?P<name>[A-Za-z_][A-Za-z0-9_]*))?)?$",
    re.IGNORECASE,
)
INTERFACE_START_RE = re.compile(r"^(?:abstract\s+)?interface\b", re.IGNORECASE)
INTERFACE_END_RE = re.compile(r"^end\s*interface\b", re.IGNORECASE)
TYPE_DEF_START_RE = re.compile(r"^type\b(?!\s*\()", re.IGNORECASE)
TYPE_DEF_END_RE = re.compile(r"^end\s*type\b", re.IGNORECASE)
ENUM_START_RE = re.compile(r"^enum\b", re.IGNORECASE)
ENUM_END_RE = re.compile(r"^end\s*enum\b", re.IGNORECASE)
CONTAINS_RE = re.compile(r"^contains$", re.IGNORECASE)

# Specification statements (cannot come after executable statements)
SPEC_STMT_RE = re.compile(
    r"^(?:use|import|implicit|include|parameter|dimension|common|equivalence|save|"
    r"data|namelist|external|intrinsic|intent|allocatable|pointer|target|"
    r"optional|value|volatile|asynchronous|contiguous|public|private|"
    r"protected|sequence|bind|procedure|generic|final|format|"
    r"integer|real|double\s+precision|double\s+complex|complex|logical|character|"
    r"byte|type\s*\(|class\s*\(|entry)\b",
    re.IGNORECASE,
)

# DO loop header & END DO
DO_STMT_RE = re.compile(
    r"^(?:(?P<num_label>\d+)\s+)?"
    r"(?:(?P<construct_name>[A-Za-z_][A-Za-z0-9_]*)\s*:\s*)?"
    r"do\b(?P<rest>.*)$",
    re.IGNORECASE,
)
END_DO_RE = re.compile(
    r"^(?:(?P<num_label>\d+)\s+)?end\s*do(?:\s+(?P<construct_name>[A-Za-z_][A-Za-z0-9_]*))?$",
    re.IGNORECASE,
)
LABELED_STMT_RE = re.compile(r"^(?P<num_label>\d+)\s+(?P<body>.*)$")
RETURN_STMT_RE = re.compile(r"^(?:\d+\s+)?return\b", re.IGNORECASE)


@dataclasses.dataclass
class LogicalStmt:
    start_line: int  # 1-based inclusive
    end_line: int    # 1-based inclusive
    kind: str        # "stmt" | "pp" | "directive" | "comment" | "blank"
    code: str        # comment-stripped, continuation-joined, trimmed
    indent: str      # leading whitespace of start_line
    pp_branch: Tuple[Tuple[int, int], ...]
    raw_first: str


@dataclasses.dataclass
class ProcSpan:
    kind: str  # "subroutine" | "function" | "program"
    name: str
    header_start: int
    header_end: int
    end_stmt_start: int
    end_stmt_end: int
    is_pure_or_elem: bool
    pp_branch: Tuple[Tuple[int, int], ...]
    contains_line: Optional[int] = None
    first_exec_stmt_idx: Optional[int] = None
    indent: str = "  "
    declared_vars: Set[str] = dataclasses.field(default_factory=set)
    array_vars: Set[str] = dataclasses.field(default_factory=set)
    assumed_size_vars: Set[str] = dataclasses.field(default_factory=set)
    allocatable_vars: Set[str] = dataclasses.field(default_factory=set)
    pointer_vars: Set[str] = dataclasses.field(default_factory=set)
    optional_vars: Set[str] = dataclasses.field(default_factory=set)
    derived_vars: Set[str] = dataclasses.field(default_factory=set)


@dataclasses.dataclass
class LoopTarget:
    loop_idx: int
    primary_loop_id: str
    static_loop_ids: List[str]
    enclosing_func: str
    enclosing_func_sym: str
    rel_path: str
    source_line: int
    classification: str
    bound_expr: str
    accesses: List[dict]
    loop_kind: str = "do_loop"
    csr: Optional[dict] = None
    remedies: Set[str] = dataclasses.field(default_factory=set)
    # Arrays the loop is known to access but whose address is not reported.
    unhooked: List[str] = dataclasses.field(default_factory=list)


def strip_comment_preserve_strings(line: str) -> Tuple[str, bool]:
    """Strip Fortran `!` comment outside quotes; return (code_part, has_trailing_amp)."""
    in_s = False
    in_d = False
    out = []
    i = 0
    n = len(line)
    while i < n:
        c = line[i]
        if in_s:
            out.append(c)
            if c == "'":
                if i + 1 < n and line[i + 1] == "'":
                    out.append("'")
                    i += 2
                    continue
                in_s = False
        elif in_d:
            out.append(c)
            if c == '"':
                if i + 1 < n and line[i + 1] == '"':
                    out.append('"')
                    i += 2
                    continue
                in_d = False
        else:
            if c == "!":
                break
            if c == "'":
                in_s = True
            elif c == '"':
                in_d = True
            out.append(c)
        i += 1
    text = "".join(out).rstrip()
    has_amp = text.endswith("&")
    if has_amp:
        text = text[:-1].rstrip()
    return text, has_amp


MACRO_DO_RE = re.compile(
    r"^(?:(?P<cname>[A-Za-z_]\w*)\s*:\s*)?do\s+[A-Za-z_]\w*\s*=\s*"
    r"(?P<macro>[A-Za-z_]\w*\s*(?:\(.*\))?)$",
    re.IGNORECASE,
)
ASSIGN_STMT_RE = re.compile(
    r"^(?!(?:if|where|forall|do|call|else|elseif|select|case|write|read|print)\b\s*\()"
    r"[A-Za-z_][\w%\s]*(?:\([^=]*\)[\w%\s]*)*=(?![=>])",
    re.IGNORECASE,
)
MASKED_BLOCK_START_RE = re.compile(r"^(?:\w+\s*:\s*)?(?:where|forall)\s*\(", re.IGNORECASE)
MASKED_BLOCK_END_RE = re.compile(r"^end\s*(?:where|forall)\b", re.IGNORECASE)


def parse_macro_do(code: str) -> Optional[Tuple[Optional[str], str]]:
    """`do c = CELLS()` -> (construct name, macro text). The range is only known
    to the preprocessor, so the text is passed on for it to expand."""
    m = MACRO_DO_RE.match(code.strip())
    if not m or len(split_top_level(m.group("macro"))) != 1:
        return None
    return m.group("cname"), m.group("macro").strip()


def balanced_rest(code: str) -> str:
    """Text after the first balanced parenthesis group of `code`."""
    depth = 0
    for i, ch in enumerate(code):
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return code[i + 1 :].strip()
    return ""


IF_RETURN_TAIL_RE = re.compile(r"\breturn\s*(?:!.*)?\s*\Z", re.IGNORECASE)


def is_if_return(code: str) -> bool:
    m = re.match(r"^(?:\d+\s+)?(if\s*\(.*)$", code, re.IGNORECASE)
    return bool(m) and balanced_rest(m.group(1)).lower() == "return"


def is_timeable_array_stmt(stmts: Sequence["LogicalStmt"], idx: int, proc_start: int) -> bool:
    """True for a plain assignment that hooks can bracket: not inside a
    WHERE/FORALL construct and not governed by a directive."""
    st = stmts[idx]
    if st.kind != "stmt" or not ASSIGN_STMT_RE.match(st.code):
        return False
    prev = idx - 1
    while prev >= 0 and stmts[prev].kind in ("blank", "comment"):
        prev -= 1
    if prev >= 0 and stmts[prev].kind == "directive":
        return False
    depth = 0
    for s in stmts[:idx]:
        if s.start_line < proc_start or s.kind != "stmt":
            continue
        if MASKED_BLOCK_END_RE.match(s.code):
            depth -= 1
        elif MASKED_BLOCK_START_RE.match(s.code) and not balanced_rest(s.code):
            depth += 1
    return depth == 0


def parse_free_form_statements(lines: Sequence[str]) -> List[LogicalStmt]:
    """Group physical lines into logical free-form Fortran statements with #if tracking."""
    stmts: List[LogicalStmt] = []
    pp_stack: List[Tuple[int, int]] = []
    next_pp_group = 1

    i = 0
    n = len(lines)
    while i < n:
        raw = lines[i]
        stripped = raw.strip()
        line_no = i + 1
        indent = raw[: len(raw) - len(raw.lstrip(" \t"))]

        # Preprocessor lines
        if PP_LINE_RE.match(raw):
            if PP_IF_RE.match(raw):
                pp_stack.append((next_pp_group, 0))
                next_pp_group += 1
            elif PP_ELSE_RE.match(raw):
                if pp_stack:
                    gid, br = pp_stack[-1]
                    pp_stack[-1] = (gid, br + 1)
            elif PP_ENDIF_RE.match(raw):
                if pp_stack:
                    pp_stack.pop()
            # Handle C-style backslash continuation on preprocessor lines
            end_i = i
            while end_i + 1 < n and lines[end_i].rstrip().endswith("\\"):
                end_i += 1
            stmts.append(
                LogicalStmt(
                    start_line=line_no,
                    end_line=end_i + 1,
                    kind="pp",
                    code=stripped,
                    indent=indent,
                    pp_branch=tuple(pp_stack),
                    raw_first=raw,
                )
            )
            i = end_i + 1
            continue

        if not stripped:
            stmts.append(
                LogicalStmt(line_no, line_no, "blank", "", indent, tuple(pp_stack), raw)
            )
            i += 1
            continue

        if DIRECTIVE_PREFIX_RE.match(raw):
            # Join directive continuations (`!$omp ... &` followed by `!$omp& ...`)
            end_i = i
            code_parts = [stripped]
            while lines[end_i].rstrip().endswith("&") and end_i + 1 < n:
                end_i += 1
                code_parts.append(lines[end_i].strip())
            stmts.append(
                LogicalStmt(
                    start_line=line_no,
                    end_line=end_i + 1,
                    kind="directive",
                    code=" ".join(code_parts),
                    indent=indent,
                    pp_branch=tuple(pp_stack),
                    raw_first=raw,
                )
            )
            i = end_i + 1
            continue

        if stripped.startswith("!"):
            stmts.append(
                LogicalStmt(
                    line_no, line_no, "comment", stripped, indent, tuple(pp_stack), raw
                )
            )
            i += 1
            continue

        # Normal Fortran statement (may span continuation lines with `&`)
        cur_branch = tuple(pp_stack)
        code_part, has_amp = strip_comment_preserve_strings(raw)
        parts = [code_part.strip()]
        end_i = i
        while has_amp and end_i + 1 < n:
            end_i += 1
            nxt = lines[end_i]
            nxt_s = nxt.strip()
            if not nxt_s or (nxt_s.startswith("!") and not DIRECTIVE_PREFIX_RE.match(nxt)):
                continue
            if PP_LINE_RE.match(nxt):
                # Do not swallow preprocessor directives inside continuation; stop cleanly.
                end_i -= 1
                break
            nxt_code, has_amp = strip_comment_preserve_strings(nxt)
            nxt_code = nxt_code.lstrip()
            if nxt_code.startswith("&"):
                nxt_code = nxt_code[1:].lstrip()
            parts.append(nxt_code)

        joined = " ".join(p for p in parts if p).strip()
        stmts.append(
            LogicalStmt(
                start_line=line_no,
                end_line=end_i + 1,
                kind="stmt",
                code=joined,
                indent=indent,
                pp_branch=cur_branch,
                raw_first=raw,
            )
        )
        i = end_i + 1

    return stmts


def split_top_level(text: str, sep: str = ",") -> List[str]:
    """Split `text` by `sep` at parenthesis/bracket depth 0 outside string literals."""
    parts: List[str] = []
    cur: List[str] = []
    depth = 0
    in_s = False
    in_d = False
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if in_s:
            cur.append(c)
            if c == "'":
                if i + 1 < n and text[i + 1] == "'":
                    cur.append("'")
                    i += 2
                    continue
                in_s = False
        elif in_d:
            cur.append(c)
            if c == '"':
                if i + 1 < n and text[i + 1] == '"':
                    cur.append('"')
                    i += 2
                    continue
                in_d = False
        else:
            if c == "'":
                in_s = True
                cur.append(c)
            elif c == '"':
                in_d = True
                cur.append(c)
            elif c in "([":
                depth += 1
                cur.append(c)
            elif c in ")]":
                depth = max(0, depth - 1)
                cur.append(c)
            elif c == sep and depth == 0:
                parts.append("".join(cur).strip())
                cur = []
            else:
                cur.append(c)
        i += 1
    parts.append("".join(cur).strip())
    return parts


def parse_do_bounds(code: str) -> Optional[Tuple[Optional[str], Optional[str], str, str, str]]:
    """Parse a Fortran DO header into (num_label, construct_name, lb, ub, step).

    Returns None for `DO WHILE`, plain infinite `DO`, multi-statement `;` lines,
    or unparseable headers.
    """
    # Avoid rewriting semicolon-packed multi-statement lines (`do i=1,n; ...; end do`)
    if len(split_top_level(code, ";")) > 1:
        return None
    m = DO_STMT_RE.match(code.strip())
    if not m:
        return None
    num_label = m.group("num_label")
    cname = m.group("construct_name")
    rest = m.group("rest").strip()
    if not rest:
        return None

    # Handle optional leading numeric label after `do`: `do 100 i = 1, n` or `do 100, i = 1, n`
    lbl_m = re.match(r"^(\d+)\s*,?\s+(.*)$", rest)
    if lbl_m:
        num_label = lbl_m.group(1)
        rest = lbl_m.group(2).strip()

    low = rest.lower()
    if low.startswith("while"):
        return None

    # Handle `do concurrent (i = lb:ub[:step])` (single index only)
    if low.startswith("concurrent"):
        cm = re.match(r"^concurrent\s*\((.*)\)\s*$", rest, re.IGNORECASE)
        if not cm:
            return None
        inner = cm.group(1).strip()
        # Only parse single-index `iv = lb:ub[:step]` (no comma-separated multi-index)
        if len(split_top_level(inner, ",")) != 1:
            return None
        eq_parts = split_top_level(inner, "=")
        if len(eq_parts) != 2:
            return None
        range_parts = split_top_level(eq_parts[1], ":")
        if len(range_parts) == 2:
            return (num_label, cname, range_parts[0], range_parts[1], "1")
        if len(range_parts) == 3:
            return (num_label, cname, range_parts[0], range_parts[1], range_parts[2])
        return None

    # Optional comma after `do` (`do, i = 1, n`)
    if rest.startswith(","):
        rest = rest[1:].strip()

    # Standard `iv = lb, ub [, step]`
    # Find first `=` at paren depth 0
    eq_idx = -1
    depth = 0
    for idx, ch in enumerate(rest):
        if ch in "([":
            depth += 1
        elif ch in ")]":
            depth = max(0, depth - 1)
        elif ch == "=" and depth == 0:
            eq_idx = idx
            break
    if eq_idx <= 0:
        return None
    iv_str = rest[:eq_idx].strip()
    if not re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", iv_str):
        return None
    rhs = rest[eq_idx + 1 :].strip()
    parts = split_top_level(rhs, ",")
    if len(parts) == 2:
        return (num_label, cname, parts[0], parts[1], "1")
    if len(parts) == 3:
        return (num_label, cname, parts[0], parts[1], parts[2])
    return None


def scan_var_attrs_in_decl(code: str, proc: ProcSpan) -> None:
    """Heuristically extract declared/array/assumed-size/allocatable/pointer/optional attrs."""
    low = code.lower()
    if "::" in code:
        lhs, rhs = code.split("::", 1)
        lhs_low = lhs.lower()
        has_alloc = "allocatable" in lhs_low
        has_ptr = bool(re.search(r"\bpointer\b", lhs_low))
        has_opt = bool(re.search(r"\boptional\b", lhs_low))
        is_derived = bool(re.match(r"^\s*(?:type|class)\s*\(", lhs_low))
        lhs_has_dim = bool(re.search(r"\bdimension\s*\(", lhs_low))
        lhs_assumed = bool(re.search(r"\bdimension\s*\([^)]*\*\s*\)", lhs_low))
        for item in split_top_level(rhs, ","):
            # Strip initialization `= ...` or `=> ...`
            item_no_init = split_top_level(item, "=")[0].strip()
            vm = re.match(
                r"^([A-Za-z_][A-Za-z0-9_]*)\s*(?:\((.*)\))?(?:\s*\*\s*\w+)?$",
                item_no_init,
            )
            if not vm:
                continue
            vname = vm.group(1).lower()
            dims = vm.group(2) or ""
            proc.declared_vars.add(vname)
            if lhs_has_dim or bool(dims.strip()):
                proc.array_vars.add(vname)
            if has_alloc:
                proc.allocatable_vars.add(vname)
            if has_ptr:
                proc.pointer_vars.add(vname)
            if has_opt:
                proc.optional_vars.add(vname)
            if is_derived:
                proc.derived_vars.add(vname)
            if lhs_assumed or re.search(r"(?:^|,)\s*\*\s*$", dims):
                proc.assumed_size_vars.add(vname)
    else:
        # Standalone attribute statements: `dimension a(*)`, `optional a, b`
        for kw, target in (
            ("allocatable", proc.allocatable_vars),
            ("pointer", proc.pointer_vars),
            ("optional", proc.optional_vars),
        ):
            m = re.match(rf"^{kw}\s+(.*)$", low)
            if m:
                for item in split_top_level(m.group(1), ","):
                    vm = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)", item.strip())
                    if vm:
                        target.add(vm.group(1).lower())
        dm = re.match(r"^dimension\s+(.*)$", low)
        if dm:
            for item in split_top_level(dm.group(1), ","):
                vm = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*\((.*)\)$", item.strip())
                if vm:
                    proc.array_vars.add(vm.group(1).lower())
                    if re.search(r"(?:^|,)\s*\*\s*$", vm.group(2)):
                        proc.assumed_size_vars.add(vm.group(1).lower())


def collect_module_var_attrs(stmts: Sequence[LogicalStmt]) -> ProcSpan:
    """Collect module-level variable attributes (outside procedures/types/interfaces)."""
    mod_bag = ProcSpan(
        kind="module",
        name="",
        header_start=0,
        header_end=0,
        end_stmt_start=0,
        end_stmt_end=0,
        is_pure_or_elem=False,
        pp_branch=(),
    )
    interface_depth = 0
    typedef_depth = 0
    enum_depth = 0
    proc_depth = 0
    for st in stmts:
        if st.kind != "stmt":
            continue
        code = st.code
        if INTERFACE_START_RE.match(code):
            interface_depth += 1
            continue
        if INTERFACE_END_RE.match(code):
            interface_depth = max(0, interface_depth - 1)
            continue
        if interface_depth > 0:
            continue
        if TYPE_DEF_START_RE.match(code):
            typedef_depth += 1
            continue
        if TYPE_DEF_END_RE.match(code):
            typedef_depth = max(0, typedef_depth - 1)
            continue
        if ENUM_START_RE.match(code):
            enum_depth += 1
            continue
        if ENUM_END_RE.match(code):
            enum_depth = max(0, enum_depth - 1)
            continue
        if typedef_depth > 0 or enum_depth > 0:
            continue
        if PROC_HEADER_RE.match(code):
            proc_depth += 1
            continue
        if proc_depth > 0:
            if END_PROC_RE.match(code):
                proc_depth = max(0, proc_depth - 1)
            continue
        if SPEC_STMT_RE.match(code):
            scan_var_attrs_in_decl(code, mod_bag)
    return mod_bag


def has_subscripted_struct_access(
    stmts: Sequence[LogicalStmt], proc: ProcSpan, root_var: str
) -> bool:
    """Return True if `proc` accesses `root_var(...)%` (array of derived types)."""
    pat = re.compile(rf"\b{re.escape(root_var)}\s*\(", re.IGNORECASE)
    body_end = proc.contains_line or proc.end_stmt_start
    for st in stmts:
        if st.kind != "stmt":
            continue
        if st.start_line <= proc.header_end or st.start_line >= body_end:
            continue
        code = st.code
        n = len(code)
        for m in pat.finditer(code):
            idx = m.end() - 1
            depth = 0
            in_s = False
            in_d = False
            while idx < n:
                c = code[idx]
                if in_s:
                    if c == "'":
                        if idx + 1 < n and code[idx + 1] == "'":
                            idx += 2
                            continue
                        in_s = False
                elif in_d:
                    if c == '"':
                        if idx + 1 < n and code[idx + 1] == '"':
                            idx += 2
                            continue
                        in_d = False
                else:
                    if c == "'":
                        in_s = True
                    elif c == '"':
                        in_d = True
                    elif c == "(":
                        depth += 1
                    elif c == ")":
                        depth -= 1
                        if depth == 0:
                            j = idx + 1
                            while j < n and code[j].isspace():
                                j += 1
                            if j < n and code[j] == "%":
                                return True
                            break
                idx += 1
    return False


def find_procedures(stmts: Sequence[LogicalStmt]) -> List[ProcSpan]:
    """Identify all top-level and contained procedures (excluding INTERFACE blocks)."""
    procs: List[ProcSpan] = []
    proc_stack: List[ProcSpan] = []
    interface_depth = 0
    typedef_depth = 0
    enum_depth = 0

    for idx, st in enumerate(stmts):
        if st.kind != "stmt":
            continue
        code = st.code

        if INTERFACE_START_RE.match(code):
            interface_depth += 1
            continue
        if INTERFACE_END_RE.match(code):
            interface_depth = max(0, interface_depth - 1)
            continue
        if interface_depth > 0:
            continue

        if TYPE_DEF_START_RE.match(code):
            typedef_depth += 1
            continue
        if TYPE_DEF_END_RE.match(code):
            typedef_depth = max(0, typedef_depth - 1)
            continue
        if ENUM_START_RE.match(code):
            enum_depth += 1
            continue
        if ENUM_END_RE.match(code):
            enum_depth = max(0, enum_depth - 1)
            continue
        if typedef_depth > 0 or enum_depth > 0:
            continue

        pm = PROC_HEADER_RE.match(code)
        if pm:
            prefix = pm.group("prefix").lower()
            kind = pm.group("kind").lower()
            name = pm.group("name")
            is_pure = bool(re.search(r"\bpure\b", prefix)) and not bool(
                re.search(r"\bimpure\b", prefix)
            )
            is_elem = bool(re.search(r"\belemental\b", prefix)) and not bool(
                re.search(r"\bimpure\b", prefix)
            )
            span = ProcSpan(
                kind=kind,
                name=name,
                header_start=st.start_line,
                header_end=st.end_line,
                end_stmt_start=0,
                end_stmt_end=0,
                is_pure_or_elem=(is_pure or is_elem),
                pp_branch=st.pp_branch,
                indent=st.indent + "  ",
            )
            proc_stack.append(span)
            continue

        if proc_stack:
            cur = proc_stack[-1]
            if CONTAINS_RE.match(code) and cur.contains_line is None:
                cur.contains_line = st.start_line
                continue

            em = END_PROC_RE.match(code)
            if em:
                ekind = (em.group("kind") or "").lower()
                if not ekind or ekind == cur.kind:
                    cur.end_stmt_start = st.start_line
                    cur.end_stmt_end = st.end_line
                    procs.append(cur)
                    proc_stack.pop()
                    continue

            if cur.contains_line is None:
                if cur.first_exec_stmt_idx is None:
                    if SPEC_STMT_RE.match(code):
                        scan_var_attrs_in_decl(code, cur)
                    else:
                        cur.first_exec_stmt_idx = idx

    return procs


def find_matching_end_do(
    stmts: Sequence[LogicalStmt],
    do_idx: int,
    num_label: Optional[str],
    construct_name: Optional[str],
    proc_end_line: int,
) -> Optional[int]:
    """Find statement index of the matching END DO (or labeled CONTINUE/END DO)."""
    do_stmt = stmts[do_idx]
    if num_label:
        for j in range(do_idx + 1, len(stmts)):
            sj = stmts[j]
            if sj.start_line >= proc_end_line:
                break
            if sj.kind != "stmt":
                continue
            lm = LABELED_STMT_RE.match(sj.code)
            if lm and lm.group("num_label") == num_label:
                body = lm.group("body").strip().lower()
                # Safe to place exit hook after labeled CONTINUE or labeled END DO
                if body == "continue" or re.match(r"^end\s*do\b", body):
                    if sj.pp_branch == do_stmt.pp_branch:
                        return j
                return None
        return None

    depth = 1
    for j in range(do_idx + 1, len(stmts)):
        sj = stmts[j]
        if sj.start_line >= proc_end_line:
            break
        if sj.kind != "stmt":
            continue
        em = END_DO_RE.match(sj.code)
        if em:
            depth -= 1
            if depth == 0:
                ecname = em.group("construct_name")
                if construct_name and ecname and ecname.lower() != construct_name.lower():
                    return None
                if sj.pp_branch != do_stmt.pp_branch:
                    return None
                return j
            continue
        dm = DO_STMT_RE.match(sj.code)
        if dm:
            # Labeled inner DO does not push an unlabeled END DO unless its terminator is END DO
            inner_rest = dm.group("rest").strip()
            if not re.match(r"^\d+\s*,?\s+", inner_rest):
                depth += 1
    return None


def wrap_fortran_stmt(stmt: str, indent: str, max_col: int = 116) -> List[str]:
    """Wrap a free-form Fortran statement at <= max_col characters using `&`."""
    safe_indent = indent if len(indent) <= 60 else "  "
    full = safe_indent + stmt
    if len(full) <= max_col:
        return [full + "\n"]

    out: List[str] = []
    cont_indent = safe_indent + "    "
    remaining = stmt
    cur_indent = safe_indent
    while len(cur_indent) + len(remaining) > max_col:
        budget = max_col - len(cur_indent) - 2  # space for ` &`
        if budget < 20:
            break
        # Find last safe break point (comma or space outside quotes) within budget
        split_at = -1
        in_s = False
        in_d = False
        for idx in range(min(budget, len(remaining) - 1)):
            c = remaining[idx]
            if c == "'" and not in_d:
                in_s = not in_s
            elif c == '"' and not in_s:
                in_d = not in_d
            elif not in_s and not in_d and c in (",", " "):
                split_at = idx + 1
        if split_at <= 0:
            split_at = budget
        out.append(cur_indent + remaining[:split_at].rstrip() + " &\n")
        remaining = remaining[split_at:].lstrip()
        cur_indent = cont_indent
    out.append(cur_indent + remaining + "\n")
    return out


def access_guards(
    acc: dict, proc: ProcSpan, mod_vars: ProcSpan, stmts: Sequence[LogicalStmt]
) -> Optional[Tuple[List[str], bool]]:
    """Conditions under which `acc["local_expr"]` may be referenced before the
    loop, outermost first, and whether it is assumed-size. None: not nameable."""
    expr = acc["local_expr"]
    has_comp = "%" in expr
    root_var = expr.split("%", 1)[0].lower()

    # Fortran C618 (Intel #6159): a component cannot be an array if the
    # encompassing structure is also an array (e.g. `sendbuf(p)%buf` cannot be
    # referenced as standalone `sendbuf%buf`).
    if has_comp:
        if (
            root_var in proc.array_vars
            or (root_var not in proc.declared_vars and root_var in mod_vars.array_vars)
            or has_subscripted_struct_access(stmts, proc, root_var)
        ):
            return None

    is_alloc = bool(acc.get("is_allocatable"))
    is_ptr = bool(acc.get("is_pointer"))
    is_opt = bool(acc.get("is_optional")) or (
        not has_comp and root_var in proc.optional_vars
    )
    is_assumed = bool(acc.get("is_assumed_size")) or (
        not has_comp and root_var in proc.assumed_size_vars
    )

    # Reconcile allocatable vs pointer using in-file declarations so we NEVER
    # emit `allocated()` on a pointer or non-allocatable dummy/local variable.
    if not has_comp:
        if root_var in proc.declared_vars:
            is_alloc = root_var in proc.allocatable_vars
            is_ptr = root_var in proc.pointer_vars
        elif root_var in mod_vars.declared_vars:
            is_alloc = root_var in mod_vars.allocatable_vars
            is_ptr = root_var in mod_vars.pointer_vars
        elif is_alloc and is_ptr:
            # Older codebase_map.json could set both when a pointer aliased an
            # allocatable target; the in-scope entity is the pointer.
            is_alloc = False
    elif is_alloc and is_ptr:
        is_alloc = False

    # Build nested guards (NEVER join present/allocated/associated with `.and.` in Fortran!)
    guards: List[str] = []
    if is_opt and not has_comp:
        guards.append(f"present({expr})")
    elif has_comp and root_var in proc.optional_vars:
        guards.append(f"present({root_var})")
    if has_comp:
        # Guard an allocatable/pointer parent struct before inspecting `root%comp`
        if root_var in proc.pointer_vars or (
            root_var not in proc.declared_vars and root_var in mod_vars.pointer_vars
        ):
            guards.append(f"associated({root_var})")
        elif root_var in proc.allocatable_vars or (
            root_var not in proc.declared_vars and root_var in mod_vars.allocatable_vars
        ):
            guards.append(f"allocated({root_var})")
    if is_alloc:
        guards.append(f"allocated({expr})")
    elif is_ptr:
        guards.append(f"associated({expr})")
    return guards, is_assumed


def build_csr_probe_lines(
    loop_idx: int,
    csr: dict,
    lb: str,
    ub: str,
    accesses: Sequence[dict],
    proc: ProcSpan,
    mod_vars: ProcSpan,
    stmts: Sequence[LogicalStmt],
    indent: str,
) -> List[str]:
    """Structure and value-symmetry probe for a `row(i) .. row(i+1)-1` loop."""
    by_expr = {a.get("local_expr", "").lower(): a for a in accesses}
    row, col = csr.get("row_expr", ""), csr.get("col_expr", "")
    conds: List[str] = []
    for expr in (row, col):
        acc = by_expr.get(expr.lower())
        if (
            not expr
            or acc is None
            or int(acc.get("rank", 0) or 0) != 1
            or int(acc.get("elem_bytes", 0) or 0) != 4
        ):
            return []
        guarded = access_guards(acc, proc, mod_vars, stmts)
        if guarded is None or guarded[1]:
            return []
        conds.extend(c for c in guarded[0] if c not in conds)
    conds.append(f"fua_rt_should_probe_csr({loop_idx}_fua_rt_i4)")
    out = [indent + "  " * i + f"if ({c}) then\n" for i, c in enumerate(conds)]
    ind = indent + "  " * len(conds)
    out.extend(
        wrap_fortran_stmt(
            f"call fua_rt_probe_csr({loop_idx}_fua_rt_i4, int({lb}), int({ub}), "
            f"{row}, lbound({row}, 1), {col}, lbound({col}, 1))",
            ind,
        )
    )
    for k, ent in enumerate(csr.get("entry_arrays", [])[:8]):
        expr = ent.get("local_expr", "")
        acc = by_expr.get(expr.lower()) if expr else None
        if (
            acc is None
            or int(acc.get("rank", 0) or 0) != 1
            or acc.get("is_integer")
            or int(acc.get("elem_bytes", 0) or 0) not in (4, 8)
        ):
            continue
        guarded = access_guards(acc, proc, mod_vars, stmts)
        if guarded is None or guarded[1]:
            continue
        extra = [c for c in guarded[0] if c not in conds]
        for i, c in enumerate(extra):
            out.append(ind + "  " * i + f"if ({c}) then\n")
        out.extend(
            wrap_fortran_stmt(
                f"call fua_rt_probe_csr_value({loop_idx}_fua_rt_i4, "
                f"{k}_fua_rt_i4, {expr}, lbound({expr}, 1))",
                ind + "  " * len(extra),
            )
        )
        for i in range(len(extra) - 1, -1, -1):
            out.append(ind + "  " * i + "end if\n")
    for i in range(len(conds) - 1, -1, -1):
        out.append(indent + "  " * i + "end if\n")
    return out


def build_arg_hook_lines(
    loop_idx: int,
    slot: int,
    acc: dict,
    proc: ProcSpan,
    mod_vars: ProcSpan,
    stmts: Sequence[LogicalStmt],
    indent: str,
    enable_map_probes: bool,
) -> List[str]:
    """Emit guarded Fortran calls to fua_rt_arg / fua_rt_arg_ptr (+ optional map probe)."""
    guarded = access_guards(acc, proc, mod_vars, stmts)
    if guarded is None:
        return []
    guards, is_assumed = guarded
    expr = acc["local_expr"]
    root_var = expr.split("%", 1)[0].lower()
    elem_bytes = int(acc.get("elem_bytes", 0) or 0)
    rank = int(acc.get("rank", 0) or 0)
    is_map = bool(acc.get("is_map")) and bool(acc.get("is_integer"))

    inner_lines: List[str] = []
    cur_ind = indent + "  " * len(guards)
    if is_assumed:
        # Assumed-size arrays use typed generic overloads in fua_rt_arg_ptr
        # (ranks 1..4 for real/integer/complex/logical) — zero loc()/int() in user scope.
        if "%" in expr or root_var in proc.derived_vars or rank > 4:
            return []
        stmt = (
            f"call fua_rt_arg_ptr({loop_idx}_fua_rt_i4, {slot}_fua_rt_i4, "
            f"{expr}, {elem_bytes}_fua_rt_i4)"
        )
    else:
        # Normal arrays (ranks 0..7, intrinsic/OOP derived/CLASS) pass directly
        # to assumed-shape `class(*)` overloads in fua_rt_arg — zero loc()/shape()/int()
        # in user scope and zero `type(*)` restrictions!
        if rank > 7:
            return []
        stmt = (
            f"call fua_rt_arg({loop_idx}_fua_rt_i4, {slot}_fua_rt_i4, "
            f"{expr}, {elem_bytes}_fua_rt_i4)"
        )
    inner_lines.extend(wrap_fortran_stmt(stmt, cur_ind))

    if (
        enable_map_probes
        and is_map
        and (not is_assumed)
        and rank in (1, 2)
        and elem_bytes in (4, 8)
    ):
        probe_stmt = (
            f"if (fua_rt_should_probe_map({loop_idx}_fua_rt_i4, "
            f"{slot}_fua_rt_i4) /= 0_fua_rt_i4) "
            f"call fua_rt_probe_map({loop_idx}_fua_rt_i4, {slot}_fua_rt_i4, {expr})"
        )
        inner_lines.extend(wrap_fortran_stmt(probe_stmt, cur_ind))

    if not guards:
        return inner_lines

    out: List[str] = []
    for g_idx, cond in enumerate(guards):
        out.append(indent + "  " * g_idx + f"if ({cond}) then\n")
    out.extend(inner_lines)
    for g_idx in range(len(guards) - 1, -1, -1):
        out.append(indent + "  " * g_idx + "end if\n")
    return out


def c_escape(s: str) -> str:
    return (
        s.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("\n", "\\n")
        .replace("\r", "\\r")
    )


def generate_rt_table_c(
    project_name: str,
    instrumented_loops: Sequence[dict],
    instrumented_procs: Sequence[dict],
) -> str:
    """Emit self-contained C static metadata table compiled into libfua_rt.a."""
    lines = [
        "/* Auto-generated by fua-instrument. Compiled into libfua_rt.a. */",
        "#include <stddef.h>",
        '#include "fua_rt.h"',
        "",
        f'const char *const fua_rt_project_name = "{c_escape(project_name)}";',
        "",
    ]

    for lp in instrumented_loops:
        idx = lp["loop_idx"]
        args = lp["args"]
        if args:
            lines.append(f"static const fua_rt_arg_meta_t fua_args_{idx}[] = {{")
            for a in args:
                lines.append(
                    f'  {{{a["slot"]}, "{c_escape(a["local_expr"])}", '
                    f'"{c_escape(a["target_name"])}", "{c_escape(a["target_key"])}", '
                    f'{1 if a["is_map"] else 0}, {1 if a["writes"] else 0}}},'
                )
            lines.append("};")

    lines.append(f"const int32_t fua_rt_num_loops = {len(instrumented_loops)};")
    lines.append("const fua_rt_loop_meta_t fua_rt_loop_table[] = {")
    if not instrumented_loops:
        lines.append('  {0, "", "", "", 0, 0, NULL, 0, 0}')
    else:
        for lp in instrumented_loops:
            idx = lp["loop_idx"]
            args_ptr = f"fua_args_{idx}" if lp["args"] else "NULL"
            lines.append(
                f'  {{{idx}, "{c_escape(lp["loop_id"])}", '
                f'"{c_escape(lp["enclosing_func"])}", '
                f'"{c_escape(lp["rel_path"])}", {lp["source_line"]}, '
                f'{len(lp["args"])}, {args_ptr}, {1 if lp["device"] else 0}, '
                f'{len(lp["unhooked"])}}},'
            )
    lines.append("};")
    lines.append("")

    lines.append(f"const int32_t fua_rt_num_procs = {len(instrumented_procs)};")
    lines.append("const fua_rt_proc_meta_t fua_rt_proc_table[] = {")
    if not instrumented_procs:
        lines.append('  {0, "", "", "", 0}')
    else:
        for pr in instrumented_procs:
            lines.append(
                f'  {{{pr["proc_idx"]}, "{c_escape(pr["sym_name"])}", '
                f'"{c_escape(pr["display_name"])}", '
                f'"{c_escape(pr["rel_path"])}", {pr["source_line"]}}},'
            )
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


def locate_runtime_dir() -> Path:
    """Find runtime/fua_rt either in source checkout or installed prefix."""
    script_dir = Path(__file__).resolve().parent
    candidates = [
        script_dir.parent.parent / "runtime" / "fua_rt",  # source tree
        script_dir.parent / "runtime" / "fua_rt",         # share/fua/runtime/fua_rt
        script_dir.parent / "share" / "fua" / "runtime" / "fua_rt",
    ]
    for cand in candidates:
        if (cand / "fua_rt.c").is_file() and (cand / "fua_rt_mod.F90").is_file():
            return cand
    raise FileNotFoundError(
        "could not locate runtime/fua_rt directory (checked: "
        + ", ".join(str(c) for c in candidates)
        + ")"
    )


def resolve_source_rel_path(
    rel_hint: str,
    source_loc: str,
    all_rel_files: Sequence[str],
    basename_map: Dict[str, List[str]],
) -> Optional[str]:
    if rel_hint:
        norm = rel_hint.replace("\\", "/").lstrip("./")
        if norm in all_rel_files:
            return norm
    if source_loc and ":" in source_loc:
        base = source_loc.rsplit(":", 1)[0]
        matches = basename_map.get(base, [])
        if len(matches) == 1:
            return matches[0]
    return None


# Loops a converter would move to the device (see ConversionAspects.h).
DEVICE_REMEDIES = {"none", "automatic", "library_feature", "check_data"}


def dedup_accesses_for_loop(accesses: Sequence[dict]) -> List[dict]:
    """Deduplicate instrumentable array accesses in a loop by local_expr."""
    seen: Set[str] = set()
    out: List[dict] = []
    for a in accesses:
        kind = a.get("kind", "")
        if kind not in ("dat", "global"):
            continue
        expr = (a.get("local_expr") or "").strip()
        if not expr or not VALID_LOCAL_EXPR_RE.match(expr):
            continue
        # Only instrument genuine arrays (avoid scalar globals/reductions)
        rank = int(a.get("rank", 0) or 0)
        is_assumed = bool(a.get("is_assumed_size"))
        is_map = bool(a.get("is_map"))
        if rank <= 0 and not is_assumed and not is_map:
            continue
        # Avoid deep nested pointer chains (e.g. a%b%c) where intermediate pointer
        # association could be null unless it's a single component a%b.
        if expr.count("%") > 1:
            continue
        key = expr.lower()
        if key in seen:
            continue
        seen.add(key)
        out.append(a)
        if len(out) >= 32:
            break
    return out


def strip_ctx_suffix(loop_id: str) -> str:
    return re.sub(r"_ctx_\d+$", "", loop_id)


def instrument_file(
    file_path: Path,
    rel_path: str,
    file_loops: Sequence[LoopTarget],
    proc_meta_by_name: Dict[str, dict],
    next_proc_idx: List[int],
    instrumented_loops_out: List[dict],
    instrumented_procs_out: List[dict],
    skipped_out: List[dict],
    enable_proc_hooks: bool,
    enable_arg_hooks: bool,
    enable_map_probes: bool,
    all_procs: bool = False,
) -> bool:
    """Instrument one free-form Fortran file in place inside the staged copy."""
    try:
        orig_lines = file_path.read_text(encoding="utf-8", errors="replace").splitlines(
            keepends=True
        )
    except OSError as exc:
        skipped_out.append({"rel_path": rel_path, "reason": f"read_error: {exc}"})
        return False

    stmts = parse_free_form_statements(orig_lines)
    mod_vars = collect_module_var_attrs(stmts)
    procs = find_procedures(stmts)
    if not procs:
        for lp in file_loops:
            skipped_out.append(
                {
                    "loop_id": lp.primary_loop_id,
                    "rel_path": rel_path,
                    "line": lp.source_line,
                    "reason": "no_enclosing_procedure_found",
                }
            )
        return False

    # Map line -> enclosing innermost ProcSpan
    def enclosing_proc(line_no: int) -> Optional[ProcSpan]:
        cands = [
            p
            for p in procs
            if p.header_start <= line_no <= p.end_stmt_end
            and (p.contains_line is None or line_no < p.contains_line)
        ]
        if not cands:
            return None
        return min(cands, key=lambda p: p.end_stmt_end - p.header_start)

    # Insertion buckets: line_no (1-based) -> list of inserted lines
    insert_before: Dict[int, List[str]] = {}
    insert_after: Dict[int, List[str]] = {}
    touched_procs: Dict[int, ProcSpan] = {}  # key = proc.header_start

    # Locate each target DO statement in stmts
    stmt_by_line: Dict[int, int] = {}
    timed_stmts: Set[Tuple[int, str]] = set()
    replaced: Dict[int, str] = {}
    for idx, st in enumerate(stmts):
        for ln in range(st.start_line, st.end_line + 1):
            stmt_by_line[ln] = idx

    file_modified = False

    def arg_hooks(
        lp: LoopTarget, loop_idx: int, proc: ProcSpan, indent: str
    ) -> Tuple[List[dict], List[str]]:
        metas: List[dict] = []
        lines: List[str] = []
        if not enable_arg_hooks:
            return metas, lines
        written = {
            a.get(key)
            for a in lp.accesses
            for key in ("local_expr", "target_key")
            if a.get(key) and a.get("mode") != "read"
        }
        for acc in dedup_accesses_for_loop(lp.accesses):
            slot = len(metas)
            hook = build_arg_hook_lines(
                loop_idx, slot, acc, proc, mod_vars, stmts, indent, enable_map_probes
            )
            if not hook:
                continue
            metas.append(
                {
                    "slot": slot,
                    "local_expr": acc["local_expr"],
                    "target_name": acc.get("target", acc["local_expr"]),
                    "target_key": acc.get("target_key", ""),
                    "is_map": bool(acc.get("is_map"))
                    and bool(acc.get("is_integer")),
                    "writes": acc["local_expr"] in written
                    or acc.get("target_key") in written,
                }
            )
            lines.extend(hook)
        hooked = {(m["target_key"], m["target_name"]) for m in metas}
        lp.unhooked = sorted(
            {
                a.get("target", "")
                for a in lp.accesses
                if a.get("kind") in ("dat", "global")
                and (a.get("rank") or a.get("is_assumed_size"))
                and a.get("target_key")
                and (a.get("target_key"), a.get("target")) not in hooked
            }
        )
        return metas, lines

    for lp in file_loops:
        # Search exact line first, then ±2 lines for Flang location attribution
        do_idx: Optional[int] = None
        parsed_bounds = None
        macro_range: Optional[str] = None
        is_array_stmt = lp.loop_kind in ("whole_array", "array_reduction")
        if is_array_stmt:
            sidx = stmt_by_line.get(lp.source_line)
            proc = enclosing_proc(lp.source_line)
            if (
                sidx is None
                or proc is None
                or proc.is_pure_or_elem
                or not is_timeable_array_stmt(stmts, sidx, proc.header_start)
                or (lp.source_line, "stmt") in timed_stmts
            ):
                continue
            st = stmts[sidx]
            timed_stmts.add((lp.source_line, "stmt"))
            loop_idx = len(instrumented_loops_out)
            insert_before.setdefault(st.start_line, []).extend(
                wrap_fortran_stmt(
                    f"call fua_rt_loop_enter({loop_idx}_fua_rt_i4, "
                    "1_fua_rt_i8, 1_fua_rt_i8, 1_fua_rt_i8)",
                    st.indent,
                )
            )
            arg_metas, hook_lines = arg_hooks(lp, loop_idx, proc, st.indent)
            insert_before[st.start_line].extend(hook_lines)
            insert_after.setdefault(st.end_line, []).extend(
                wrap_fortran_stmt(
                    f"call fua_rt_loop_exit({loop_idx}_fua_rt_i4)", st.indent
                )
            )
            instrumented_loops_out.append(
                {
                    "loop_idx": loop_idx,
                    "loop_id": lp.primary_loop_id,
                    "static_loop_ids": lp.static_loop_ids,
                    "enclosing_func": lp.enclosing_func,
                    "rel_path": rel_path,
                    "source_line": st.start_line,
                    "has_exit_hook": True,
                    "args": arg_metas,
                    "device": lp.remedies <= DEVICE_REMEDIES,
                    "unhooked": lp.unhooked,
                }
            )
            touched_procs[proc.header_start] = proc
            file_modified = True
            continue
        for delta in (0, -1, 1, -2, 2):
            cand_line = lp.source_line + delta
            sidx = stmt_by_line.get(cand_line)
            if sidx is None:
                continue
            st = stmts[sidx]
            if st.kind != "stmt":
                continue
            pb = parse_do_bounds(st.code)
            if pb is not None:
                do_idx = sidx
                parsed_bounds = pb
                break
            mdo = parse_macro_do(st.code)
            if mdo is not None:
                do_idx = sidx
                parsed_bounds = (None, mdo[0], "", "", "")
                macro_range = mdo[1]
                break

        if do_idx is None or parsed_bounds is None:
            skipped_out.append(
                {
                    "loop_id": lp.primary_loop_id,
                    "rel_path": rel_path,
                    "line": lp.source_line,
                    "reason": "do_header_not_matched",
                }
            )
            continue

        do_stmt = stmts[do_idx]
        proc = enclosing_proc(do_stmt.start_line)
        if proc is None:
            skipped_out.append(
                {
                    "loop_id": lp.primary_loop_id,
                    "rel_path": rel_path,
                    "line": lp.source_line,
                    "reason": "outside_procedure",
                }
            )
            continue

        if proc.is_pure_or_elem:
            skipped_out.append(
                {
                    "loop_id": lp.primary_loop_id,
                    "rel_path": rel_path,
                    "line": lp.source_line,
                    "reason": "pure_or_elemental_procedure",
                }
            )
            continue

        num_label, cname, lb, ub, step = parsed_bounds
        proc_body_end = proc.contains_line or proc.end_stmt_start
        end_do_idx = find_matching_end_do(
            stmts, do_idx, num_label, cname, proc_body_end
        )

        # Walk upward past any OpenMP/OpenACC/compiler directives attached to this DO
        entry_stmt_idx = do_idx
        scan = do_idx - 1
        while scan >= 0:
            prev = stmts[scan]
            if prev.start_line <= proc.header_end:
                break
            if prev.kind in ("blank", "comment"):
                scan -= 1
                continue
            if prev.kind == "directive":
                if DIRECTIVE_END_RE.match(prev.code) or DIRECTIVE_STANDALONE_RE.match(
                    prev.code
                ):
                    break
                entry_stmt_idx = scan
                scan -= 1
                continue
            break

        entry_line = stmts[entry_stmt_idx].start_line
        indent = do_stmt.indent

        loop_idx = len(instrumented_loops_out)
        enter_lines: List[str] = []
        enter_stmt = (
            f"call fua_rt_loop_enter({loop_idx}_fua_rt_i4, "
            f"fua_rt_i8_v({lb}), fua_rt_i8_v({ub}), fua_rt_i8_v({step}))"
        )
        if macro_range is not None:
            enter_stmt = (
                f"call fua_rt_loop_enter_range({loop_idx}_fua_rt_i4, {macro_range})"
            )
        enter_lines.extend(wrap_fortran_stmt(enter_stmt, indent))

        arg_metas, hook_lines = arg_hooks(lp, loop_idx, proc, indent)
        enter_lines.extend(hook_lines)

        if enable_map_probes and lp.csr and macro_range is None:
            enter_lines.extend(
                build_csr_probe_lines(
                    loop_idx, lp.csr, lb, ub, lp.accesses, proc, mod_vars, stmts, indent
                )
            )

        insert_before.setdefault(entry_line, []).extend(enter_lines)

        has_exit = False
        if end_do_idx is not None:
            exit_stmt_idx = end_do_idx
            # Walk downward over immediately closing `!$omp end ...` / `!$acc end ...`
            scan_dn = end_do_idx + 1
            while scan_dn < len(stmts):
                nxt = stmts[scan_dn]
                if nxt.start_line >= proc_body_end:
                    break
                if nxt.kind in ("blank", "comment"):
                    scan_dn += 1
                    continue
                if nxt.kind == "directive" and DIRECTIVE_END_RE.match(nxt.code):
                    exit_stmt_idx = scan_dn
                    scan_dn += 1
                    continue
                break
            exit_line = stmts[exit_stmt_idx].end_line
            insert_after.setdefault(exit_line, []).extend(
                wrap_fortran_stmt(
                    f"call fua_rt_loop_exit({loop_idx}_fua_rt_i4)", indent
                )
            )
            has_exit = True

        instrumented_loops_out.append(
            {
                "loop_idx": loop_idx,
                "loop_id": lp.primary_loop_id,
                "static_loop_ids": lp.static_loop_ids,
                "enclosing_func": lp.enclosing_func,
                "rel_path": rel_path,
                "source_line": do_stmt.start_line,
                "has_exit_hook": has_exit,
                "args": arg_metas,
                "device": lp.remedies <= DEVICE_REMEDIES,
                "unhooked": lp.unhooked,
            }
        )
        touched_procs[proc.header_start] = proc
        file_modified = True

    if all_procs and enable_proc_hooks:
        for p in procs:
            if (
                not p.is_pure_or_elem
                and p.first_exec_stmt_idx is not None
                and p.name.lower() in proc_meta_by_name
                and p.header_start not in touched_procs
            ):
                touched_procs[p.header_start] = p
                file_modified = True

    if not file_modified:
        return False

    # Insert `use fua_rt_mod, only: ...` (and optional proc enter/exit hooks)
    # into each touched procedure.
    use_lines_template = (
        "use fua_rt_mod, only: fua_rt_i4, fua_rt_i8, fua_rt_ptr, fua_rt_i8_v, &\n"
        "  fua_rt_loop_enter, fua_rt_loop_enter_range, fua_rt_loop_exit, &\n"
        "  fua_rt_arg, fua_rt_arg_ptr, &\n"
        "  fua_rt_proc_enter, fua_rt_proc_exit, &\n"
        "  fua_rt_should_probe_map, fua_rt_probe_map, &\n"
        "  fua_rt_should_probe_csr, fua_rt_probe_csr, fua_rt_probe_csr_value\n"
    )

    for proc in touched_procs.values():
        ind = proc.indent
        prefixed_use = [ind + ln for ln in use_lines_template.splitlines(keepends=True)]
        insert_after.setdefault(proc.header_end, []).extend(prefixed_use)

        if enable_proc_hooks and proc.first_exec_stmt_idx is not None:
            first_exec = stmts[proc.first_exec_stmt_idx]
            # Only add proc hooks if first executable stmt is in the same #if branch as proc header
            if first_exec.pp_branch == proc.pp_branch:
                pidx = next_proc_idx[0]
                next_proc_idx[0] += 1
                meta = proc_meta_by_name.get(proc.name.lower(), {})
                instrumented_procs_out.append(
                    {
                        "proc_idx": pidx,
                        "sym_name": meta.get("sym_name", proc.name),
                        "display_name": meta.get("display_name", proc.name),
                        "rel_path": rel_path,
                        "source_line": proc.header_start,
                    }
                )
                # Walk upward past any OpenMP/OpenACC directives attached to first_exec
                # so proc_enter never splits a directive from its DO/region!
                pe_stmt_idx = proc.first_exec_stmt_idx
                pe_scan = pe_stmt_idx - 1
                while pe_scan >= 0:
                    prev = stmts[pe_scan]
                    if prev.start_line <= proc.header_end:
                        break
                    if prev.kind in ("blank", "comment"):
                        pe_scan -= 1
                        continue
                    if prev.kind == "directive":
                        if DIRECTIVE_END_RE.match(
                            prev.code
                        ) or DIRECTIVE_STANDALONE_RE.match(prev.code):
                            break
                        pe_stmt_idx = pe_scan
                        pe_scan -= 1
                        continue
                    break
                pe_line = stmts[pe_stmt_idx].start_line
                # Ensure proc_enter is inserted BEFORE any loop_enter placed on the same line
                pe_lines = wrap_fortran_stmt(
                    f"call fua_rt_proc_enter({pidx}_fua_rt_i4)", first_exec.indent
                )
                insert_before[pe_line] = pe_lines + insert_before.get(pe_line, [])

                # Insert proc_exit before `contains` or `end subroutine/function/program`
                # and before standalone `return` statements in the same procedure.
                proc_end_ln = proc.contains_line or proc.end_stmt_start
                insert_before.setdefault(proc_end_ln, []).extend(
                    wrap_fortran_stmt(
                        f"call fua_rt_proc_exit({pidx}_fua_rt_i4)", ind
                    )
                )
                for sj in stmts:
                    if sj.start_line < first_exec.start_line:
                        continue
                    if sj.start_line >= proc_end_ln:
                        break
                    if sj.kind == "stmt" and RETURN_STMT_RE.match(sj.code):
                        insert_before.setdefault(sj.start_line, []).extend(
                            wrap_fortran_stmt(
                                f"call fua_rt_proc_exit({pidx}_fua_rt_i4)",
                                sj.indent,
                            )
                        )
                    elif sj.kind == "stmt" and is_if_return(sj.code):
                        # `if (cond) return` -> block form, so that the exit
                        # hook runs without evaluating `cond` twice.
                        last = orig_lines[sj.end_line - 1]
                        opened = IF_RETURN_TAIL_RE.sub("then\n", last)
                        if opened == last:
                            continue
                        replaced[sj.end_line] = opened
                        insert_after[sj.end_line] = (
                            wrap_fortran_stmt(
                                f"  call fua_rt_proc_exit({pidx}_fua_rt_i4)",
                                sj.indent,
                            )
                            + [f"{sj.indent}  return\n", f"{sj.indent}end if\n"]
                            + insert_after.get(sj.end_line, [])
                        )

    # Reconstruct the file; original lines stay as they are, except for
    # `if (cond) return`, which becomes a block
    new_lines: List[str] = []
    for idx, orig in enumerate(orig_lines):
        ln = idx + 1
        if ln in insert_before:
            new_lines.extend(insert_before[ln])
        new_lines.append(replaced.get(ln, orig))
        if ln in insert_after:
            new_lines.extend(insert_after[ln])

    file_path.write_text("".join(new_lines), encoding="utf-8")
    return True


def _rmtree_handle_ro(func, path: str, _exc) -> None:
    """Make read-only files/dirs (e.g. .git/objects) removable during --force."""
    try:
        parent = os.path.dirname(path)
        if parent:
            os.chmod(parent, os.stat(parent).st_mode | stat.S_IWUSR | stat.S_IXUSR)
        if not os.path.islink(path):
            os.chmod(path, os.stat(path).st_mode | stat.S_IWUSR | stat.S_IXUSR)
    except OSError:
        pass
    func(path)


def clear_directory_contents(directory: Path) -> None:
    """Remove all entries inside `directory` without removing `directory` itself.

    Keeping `directory` intact is required when `--out-dir` is a container
    bind-mount point (e.g. Apptainer `--bind $STAGED_DIR:/work/staged`), where
    `shutil.rmtree(out_root)` fails with EROFS/EBUSY on `rmdir('/work/staged')`.
    """
    for child in list(directory.iterdir()):
        if child.is_symlink() or not child.is_dir():
            try:
                child.unlink()
            except PermissionError:
                os.chmod(directory, directory.stat().st_mode | stat.S_IWUSR | stat.S_IXUSR)
                child.unlink()
        else:
            if sys.version_info >= (3, 12):
                shutil.rmtree(child, onexc=_rmtree_handle_ro)
            else:
                shutil.rmtree(child, onerror=_rmtree_handle_ro)


def copy_source_tree(src_root: Path, dst_root: Path, ignore_fn=None) -> None:
    """Recursively copy `src_root` into `dst_root`, safe for container bind mounts.

    Never removes or calls `copystat` on `dst_root` itself (avoiding EROFS/EPERM
    on mountpoints and preventing read-only `:ro` source perms from locking the
    staged tree), while preserving symlinks and executable bits.
    """
    dst_root.mkdir(parents=True, exist_ok=True)
    for cur_src_str, dirnames, filenames in os.walk(src_root, topdown=True, followlinks=False):
        cur_src = Path(cur_src_str)
        rel = cur_src.relative_to(src_root)
        cur_dst = dst_root / rel if str(rel) != "." else dst_root

        names = list(dirnames) + list(filenames)
        ignored: Set[str] = set(ignore_fn(cur_src_str, names)) if ignore_fn else set()

        kept_dirs: List[str] = []
        for d in dirnames:
            if d in ignored:
                continue
            s_entry = cur_src / d
            d_entry = cur_dst / d
            if s_entry.is_symlink():
                if d_entry.exists() or d_entry.is_symlink():
                    d_entry.unlink()
                os.symlink(os.readlink(s_entry), d_entry)
            else:
                d_entry.mkdir(parents=True, exist_ok=True)
                try:
                    smode = stat.S_IMODE(s_entry.stat().st_mode)
                    os.chmod(d_entry, smode | stat.S_IRUSR | stat.S_IWUSR | stat.S_IXUSR)
                except OSError:
                    pass
                kept_dirs.append(d)
        dirnames[:] = kept_dirs

        for fn in filenames:
            if fn in ignored:
                continue
            s_file = cur_src / fn
            d_file = cur_dst / fn
            if s_file.is_symlink():
                if d_file.exists() or d_file.is_symlink():
                    d_file.unlink()
                os.symlink(os.readlink(s_file), d_file)
                continue
            try:
                st = s_file.lstat()
            except OSError:
                continue
            if not stat.S_ISREG(st.st_mode):
                continue
            if d_file.exists() or d_file.is_symlink():
                try:
                    if not d_file.is_symlink():
                        os.chmod(d_file, d_file.stat().st_mode | stat.S_IWUSR)
                    d_file.unlink()
                except OSError:
                    pass
            try:
                shutil.copy2(s_file, d_file)
            except OSError:
                shutil.copyfile(s_file, d_file)
                try:
                    os.chmod(d_file, stat.S_IMODE(st.st_mode) | stat.S_IRUSR | stat.S_IWUSR)
                except OSError:
                    pass


def main() -> int:
    ap = argparse.ArgumentParser(
        prog="fua-instrument",
        description=(
            "Create a full staged copy of a Fortran source tree and insert "
            "low-overhead runtime profiling hooks guided by codebase_map.json."
        ),
    )
    ap.add_argument(
        "--src", required=True, help="Original Fortran source root (read-only)"
    )
    ap.add_argument(
        "--map",
        required=True,
        dest="map_json",
        help="Path to codebase_map.json produced by fua-analyze",
    )
    ap.add_argument(
        "--out-dir",
        required=True,
        help="Destination directory for the full instrumented source copy",
    )
    ap.add_argument(
        "--force",
        action="store_true",
        help="Overwrite --out-dir if it already exists",
    )
    ap.add_argument(
        "--include-non-mesh",
        action="store_true",
        help="Also instrument loops classified as non_mesh (default: skip tiny/utility loops)",
    )
    ap.add_argument(
        "--all-procs",
        action="store_true",
        help="Also hook procedures without mesh loops, so that FUA_RT_OWNERSHIP "
        "sees every host region (slower)",
    )
    ap.add_argument(
        "--no-proc-hooks",
        action="store_true",
        help="Disable procedure enter/exit hooks (omits call-context tracking)",
    )
    ap.add_argument(
        "--no-arg-hooks",
        action="store_true",
        help="Disable array pointer/shape hooks (tracks loop counts/bounds/time only)",
    )
    ap.add_argument(
        "--no-array-stmts",
        action="store_true",
        help="Do not time whole-array assignments and array reductions",
    )
    ap.add_argument(
        "--no-map-probes",
        action="store_true",
        help="Disable one-shot integer map array value-range/permutation probing",
    )
    ap.add_argument(
        "--exclude-copy",
        action="append",
        default=[],
        help="Optional glob pattern(s) to omit from full source copy (e.g. .git)",
    )
    ap.add_argument(
        "--only-files",
        action="append",
        default=[],
        help="Only instrument files matching glob pattern(s) (still copies entire tree)",
    )
    ap.add_argument(
        "--exclude-files",
        action="append",
        default=[],
        help="Skip instrumenting files matching glob pattern(s)",
    )
    args = ap.parse_args()

    src_root = Path(args.src).resolve()
    out_root = Path(args.out_dir).resolve()
    map_path = Path(args.map_json).resolve()

    if not src_root.is_dir():
        print(f"error: --src '{src_root}' is not a directory", file=sys.stderr)
        return 1
    if not map_path.is_file():
        print(f"error: --map '{map_path}' not found", file=sys.stderr)
        return 1

    # Prevent copying into self or clobbering original tree
    if out_root == src_root or src_root in out_root.parents or out_root in src_root.parents:
        print(
            f"error: --out-dir '{out_root}' must not overlap with --src '{src_root}'",
            file=sys.stderr,
        )
        return 1

    if out_root.exists() or out_root.is_symlink():
        if out_root.is_dir() and not out_root.is_symlink():
            if any(out_root.iterdir()):
                if not args.force:
                    print(
                        f"error: --out-dir '{out_root}' is not empty "
                        f"(pass --force to replace its contents)",
                        file=sys.stderr,
                    )
                    return 1
                clear_directory_contents(out_root)
        else:
            if not args.force:
                print(
                    f"error: --out-dir '{out_root}' already exists "
                    f"(pass --force to replace)",
                    file=sys.stderr,
                )
                return 1
            out_root.unlink()

    runtime_src = locate_runtime_dir()
    cmap = json.loads(map_path.read_text(encoding="utf-8"))
    project_name = cmap.get("project_name", src_root.name)

    # 1. Full copy of the ENTIRE source tree!
    def copy_ignore(_dir: str, names: List[str]) -> Set[str]:
        if not args.exclude_copy:
            return set()
        ignored: Set[str] = set()
        for nm in names:
            for pat in args.exclude_copy:
                if fnmatch.fnmatch(nm, pat):
                    ignored.add(nm)
                    break
        return ignored

    print(f"[fua-instrument] Copying full source tree: {src_root} -> {out_root}")
    copy_source_tree(src_root, out_root, ignore_fn=copy_ignore)

    # Index all copied files (relative POSIX paths + basename lookup)
    all_rel_files: Set[str] = set()
    basename_map: Dict[str, List[str]] = {}
    for root_d, _dirs, files in os.walk(out_root):
        for fn in files:
            p = Path(root_d) / fn
            rel = p.relative_to(out_root).as_posix()
            all_rel_files.add(rel)
            basename_map.setdefault(fn, []).append(rel)

    # 2. Group & deduplicate target DO loops from codebase_map.json
    loops_by_site: Dict[Tuple[str, int, bool], LoopTarget] = {}
    skipped: List[dict] = []

    csr_by_site = {
        (c.get("source_rel_path", ""), int(c.get("source_line", 0))): c
        for c in cmap.get("csr_loops", [])
        if c.get("row_form") == "offsets"
    }
    for lp in cmap.get("loops", []):
        lkind = lp.get("loop_kind", "")
        array_stmt = lkind in ("whole_array", "array_reduction")
        if lkind not in ("do_loop", "do_unordered") and not (
            array_stmt and not args.no_array_stmts
        ):
            continue
        cls = lp.get("classification", "")
        if cls == "non_mesh" and not args.include_non_mesh:
            continue

        rel_hint = lp.get("source_rel_path", "")
        sloc = lp.get("source_loc", "")
        sline = int(lp.get("source_line", 0) or 0)
        if sline <= 0 and ":" in sloc:
            try:
                sline = int(sloc.rsplit(":", 1)[1])
            except ValueError:
                sline = 0

        rel_path = resolve_source_rel_path(rel_hint, sloc, all_rel_files, basename_map)
        if not rel_path or sline <= 0:
            skipped.append(
                {
                    "loop_id": lp.get("loop_id", ""),
                    "source_loc": sloc,
                    "reason": "source_file_or_line_unresolved",
                }
            )
            continue

        if Path(rel_path).suffix not in FREE_FORM_EXTS:
            skipped.append(
                {
                    "loop_id": lp.get("loop_id", ""),
                    "rel_path": rel_path,
                    "line": sline,
                    "reason": "non_free_form_extension",
                }
            )
            continue

        if args.only_files and not any(
            fnmatch.fnmatch(rel_path, pat) for pat in args.only_files
        ):
            continue
        if args.exclude_files and any(
            fnmatch.fnmatch(rel_path, pat) for pat in args.exclude_files
        ):
            continue

        site = (rel_path, sline, array_stmt)
        lid = lp.get("loop_id", "")
        if site not in loops_by_site:
            loops_by_site[site] = LoopTarget(
                loop_idx=-1,
                primary_loop_id=strip_ctx_suffix(lid),
                static_loop_ids=[lid],
                enclosing_func=lp.get("enclosing_func", ""),
                enclosing_func_sym=lp.get("enclosing_func_sym", ""),
                rel_path=rel_path,
                source_line=sline,
                classification=cls,
                bound_expr=lp.get("bound_expr", ""),
                accesses=list(lp.get("accesses", [])),
                loop_kind=lkind,
                csr=csr_by_site.get((rel_path, sline)),
                remedies={lp.get("remedy", "")},
            )
        else:
            existing = loops_by_site[site]
            if lid not in existing.static_loop_ids:
                existing.static_loop_ids.append(lid)
            existing.accesses.extend(lp.get("accesses", []))
            existing.remedies.add(lp.get("remedy", ""))

    loops_by_file: Dict[str, List[LoopTarget]] = {}
    for (rel_path, _sline, _arr), target in sorted(loops_by_site.items()):
        loops_by_file.setdefault(rel_path, []).append(target)

    # Index procedure metadata per file
    procs_by_file: Dict[str, Dict[str, dict]] = {}
    for pr in cmap.get("procedures", []):
        rpath = pr.get("rel_path", "")
        disp = pr.get("display_name", "")
        short = disp.rsplit("::", 1)[-1].lower()
        if rpath and short:
            procs_by_file.setdefault(rpath, {})[short] = pr

    # 3. Instrument target files inside the staged copy
    instrumented_loops: List[dict] = []
    instrumented_procs: List[dict] = []
    modified_files: List[str] = []
    next_proc_idx = [0]

    files = set(loops_by_file)
    if args.all_procs:
        files |= {p for p in procs_by_file if Path(p).suffix in FREE_FORM_EXTS}
    for rel_path in sorted(files):
        fpath = out_root / rel_path
        if not fpath.is_file():
            continue
        # Ensure writable in case original source files were read-only
        try:
            mode = fpath.stat().st_mode
            if not (mode & stat.S_IWUSR):
                fpath.chmod(mode | stat.S_IWUSR)
        except OSError:
            pass
        changed = instrument_file(
            file_path=fpath,
            rel_path=rel_path,
            file_loops=loops_by_file.get(rel_path, []),
            proc_meta_by_name=procs_by_file.get(rel_path, {}),
            next_proc_idx=next_proc_idx,
            instrumented_loops_out=instrumented_loops,
            instrumented_procs_out=instrumented_procs,
            skipped_out=skipped,
            enable_proc_hooks=not args.no_proc_hooks,
            enable_arg_hooks=not args.no_arg_hooks,
            enable_map_probes=not args.no_map_probes,
            all_procs=args.all_procs,
        )
        if changed:
            modified_files.append(rel_path)

    # 4. Install runtime/fua_rt + generated fua_rt_table.c into <out-dir>/fua_rt/
    rt_dst = out_root / "fua_rt"
    copy_source_tree(runtime_src, rt_dst)
    table_c = generate_rt_table_c(project_name, instrumented_loops, instrumented_procs)
    (rt_dst / "fua_rt_table.c").write_text(table_c, encoding="utf-8")

    # 5. Write fua_instrument_manifest.json
    manifest = {
        "schema_version": 1,
        "project_name": project_name,
        "original_src": str(src_root),
        "staged_src": str(out_root),
        "runtime_dir": str(rt_dst),
        "stats": {
            "modified_files": len(modified_files),
            "instrumented_loops": len(instrumented_loops),
            "instrumented_procs": len(instrumented_procs),
            "skipped_loops": len(skipped),
        },
        "modified_files": modified_files,
        "loops": instrumented_loops,
        "procedures": instrumented_procs,
        "skipped": skipped,
    }
    manifest_path = out_root / "fua_instrument_manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    print(
        f"[fua-instrument] Instrumented {len(instrumented_loops)} loop(s) across "
        f"{len(modified_files)} file(s) ({len(instrumented_procs)} proc(s), "
        f"{len(skipped)} skipped)"
    )
    # Inside a container the paths below do not exist on the build machine.
    contained = any(
        os.environ.get(v) for v in ("APPTAINER_CONTAINER", "SINGULARITY_CONTAINER")
    ) or Path("/.dockerenv").exists()
    host = "${STAGED_DIR}" if contained else str(out_root)
    rt_host = f"{host}/fua_rt"
    print(f"[fua-instrument] Runtime staged at: {rt_dst}")
    print(f"[fua-instrument] Manifest written:  {manifest_path}")
    print("")
    print("Next steps on your Cray / Intel build machine:")
    if contained:
        print(f"  STAGED_DIR is the host directory that is bound to {out_root}.")
    print(f"  1. Build the FUA runtime with your native compilers:")
    print(f"       FC=ftn CC=cc {rt_host}/build_fua_rt.sh")
    print(f"     (or FC=ifx CC=icx / FC=ifort CC=icc)")
    print(f"  2. Build your application in '{host}' adding:")
    print(f"       Fortran flag: -I{rt_host}")
    print(f"       Link flag:    {rt_host}/libfua_rt.a -lpthread")
    print(f"       (add -Wl,--export-dynamic if you will use LD_PRELOAD)")
    print(f"  3. Run your configuration (rank 0 writes fua_runtime_rank0.json on exit):")
    print(f"       FUA_RT_OUT=/path/to/out/runtime ./your_app <args>")
    print(f"     (optional: prepend LD_PRELOAD={rt_host}/libfua_rt_preload.so to track WORK/malloc pools)")
    print(f"  4. Fuse runtime results back into fua-analyze:")
    print(f"       fua-analyze --manifest project.fua.json \\")
    print(f"         --runtime-profile /path/to/out/runtime/fua_runtime_rank0.json \\")
    print(f"         --out-dir /path/to/out/report_fused --emit-reports --emit-umesh")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
