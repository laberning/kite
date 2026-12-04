#!/usr/bin/env python3
"""Doxygen coverage gate for the C++ sources, for hosts that have no Doxygen installed.

The rules are the project's code-style rules, checked on the text:

1. Every file under `src/`, `sim/` and `tests/` starts with `@file`, `@brief` and `@ingroup`, and the
   group is one `src/doxygen_groups.h` defines.
2. In a header, every class, struct and enum, every enum value, every function (a declaration or an
   inline definition, `override`s and `= default` / `= delete` aside), every constant and every member
   variable is documented: a `///` block above it, or a trailing `///<`. A member or an enum value needs
   one of the two as well.
3. In a source file, a function in an anonymous namespace or marked `static` is documented too.
4. Test sources (`tests/` outside `tests/support/`) need the file header only.

It is a line-based reader, not a C++ parser: it knows braces, `namespace`, `class`/`struct`/`enum`
and function bodies, which is all the sources of this repository use. A line it cannot classify is
left alone. Run via `make doxygen-check`, part of `make lint`.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
ROOTS = ("src", "sim", "tests", "loader")
# The generated Bridle headers (scripts/bridle-update.sh) are not Kite's to document: they carry their own
# comments and no Doxygen file header.
GENERATED_DIRS = ("src/bridle", "tests/bridle")
GROUPS_FILE = REPO_ROOT / "src" / "doxygen_groups.h"

TYPE_RE = re.compile(r"^(?:template\s*<[^>]*>\s*)?(class|struct|enum(?:\s+class)?|union)\s+(\w+)")
NAMESPACE_RE = re.compile(r"^namespace\b")
CONTROL_RE = re.compile(r"^(if|for|while|switch|else|do|return|case|default|try|catch|using|typedef|static_assert|#)\b")
FUNC_RE = re.compile(r"\b\w+\s*\(")
MEMBER_RE = re.compile(r"^(?:static\s+|inline\s+|const\s+|constexpr\s+|mutable\s+|volatile\s+)*[\w:<>,\s\*&\[\]]+?\s+[\*&]?(\w+)(?:\[[^\]]*\])?\s*(?:\{[^;]*\}|=\s*[^;]+)?;")
ENUM_VALUE_RE = re.compile(r"^(\w+)\s*(?:=\s*[^,]+)?,?\s*(?:///<.*)?$")


def groups() -> set[str]:
    return set(re.findall(r"@defgroup\s+(\w+)", GROUPS_FILE.read_text(encoding="utf-8")))


def is_doc(line: str) -> bool:
    return line.lstrip().startswith("///")


def check_header_tags(path: Path, lines: list[str], known: set[str], errors: list[str]) -> None:
    head = "\n".join(lines[:30])
    rel = path.relative_to(REPO_ROOT)
    for tag in ("@file", "@brief", "@ingroup"):
        if tag not in head:
            errors.append(f"{rel}:1: the file header has no {tag}")
    found = re.search(r"@ingroup\s+(\w+)", head)
    if found and found[1] not in known:
        errors.append(f"{rel}:1: @ingroup {found[1]} is not defined in src/doxygen_groups.h")


def check(path: Path, known: set[str]) -> list[str]:
    text = path.read_text(encoding="utf-8")
    lines = text.split("\n")
    rel = path.relative_to(REPO_ROOT)
    errors: list[str] = []
    if path.name != "doxygen_groups.h":
        check_header_tags(path, lines, known, errors)
    is_header = path.suffix == ".h"
    if rel.parts[0] == "tests" and not rel.parts[1] == "support":
        return errors  # test sources: the file header only; their cases and local helpers are named for what they check
    stack: list[str] = []  # 'namespace' | 'class' | 'enum' | 'func' | 'other' | 'anon'
    documented = False  # the previous lines form a /// block
    in_comment = False
    pending_decl = False  # inside a multi-line declaration whose first line was already judged
    if_docs: list[bool] = []  # whether a comment preceded each open `#if`
    documented_names: set[str] = set()  # functions with a comment so far in this file
    for number, raw in enumerate(lines, 1):
        line = raw.strip()
        if in_comment:
            in_comment = "*/" not in line
            continue
        if line.startswith("/*"):
            in_comment = "*/" not in line
            continue
        if not line:
            documented = False
            continue
        if is_doc(line):
            documented = True
            continue
        if line.startswith("//"):
            continue
        if line.startswith("#"):  # a preprocessor line neither documents nor interrupts what follows
            if line.startswith(("#if", "#ifdef", "#ifndef")):
                if_docs.append(documented)
            elif line.startswith(("#else", "#elif")) and if_docs:
                documented = if_docs[-1]  # the other branch declares the same thing: the same comment covers it
            elif line.startswith("#endif") and if_docs:
                if_docs.pop()
            continue
        code = re.sub(r"//.*$", "", line).strip()
        trailing_doc = "///<" in line
        if not trailing_doc and not re.search(r"[;{}]\s*(///<.*)?$", code):  # a statement over several lines
            for ahead in lines[number:number + 8]:
                if "///<" in ahead:
                    trailing_doc = True
                if re.search(r"[;{]\s*(///<.*)?$", ahead.strip()):
                    break
        scope = stack[-1] if stack else "namespace"
        judged = documented or trailing_doc
        if pending_decl:
            pending_decl = not re.search(r"[;{]\s*$", code)
        elif scope in ("namespace", "anon", "class", "enum") and code and not CONTROL_RE.match(code):
            kind = TYPE_RE.match(code)
            needs = None
            if scope == "enum":
                if ENUM_VALUE_RE.match(code):
                    needs = "enum value"
            elif kind and not code.rstrip().endswith(";"):
                needs = kind[1].split()[0]
            elif NAMESPACE_RE.match(code):
                needs = None
            elif code.startswith(("public:", "private:", "protected:", "}", "friend ", "template", "extern", "namespace")):
                needs = None
            elif FUNC_RE.search(code) and "=" not in code.split("(")[0]:
                name = re.search(r"(~?\w+|operator\S*)\s*\(", code)
                special = bool(name and (name[1].startswith(("~", "operator"))))
                overload = bool(name and name[1] in documented_names)  # one comment covers an overload set
                if name and judged:
                    documented_names.add(name[1])
                overriding = special or overload or bool(re.search(r"\boverride\b|=\s*(default|delete)\b", code))
                multi = not re.search(r"[;{]\s*$", code) and "=" not in code
                if not overriding and (is_header or scope == "anon" or code.startswith("static ")):
                    if is_header or scope == "anon" or code.startswith("static "):
                        needs = "function"
                pending_decl = multi
            elif re.search(r"=\s*(delete|default)\s*;", code):
                needs = None
            elif MEMBER_RE.match(code):
                needs = "member" if scope == "class" else "constant"
            if needs and not judged:
                # A source file's functions need a comment only in an anonymous namespace or when static.
                errors.append(f"{rel}:{number}: undocumented {needs}: {code[:80]}")
        if not code:
            documented = False
            continue
        # Brace bookkeeping (strings and chars skipped crudely).
        stripped = re.sub(r'"(\\.|[^"\\])*"|\'(\\.|[^\'\\])*\'', '""', code)
        for char_index, char in enumerate(stripped):
            if char == "{":
                head_text = stripped[:char_index].strip()
                if NAMESPACE_RE.match(head_text):
                    stack.append("anon" if head_text == "namespace" else "namespace")
                elif TYPE_RE.match(head_text):
                    stack.append("enum" if head_text.startswith("enum") else "class")
                elif ")" in head_text or head_text.endswith(("const", "override", "noexcept", "else", "do", "try")) or head_text.startswith(("if", "for", "while", "switch")):
                    stack.append("func")
                else:
                    stack.append("other")
            elif char == "}" and stack:
                stack.pop()
        documented = False
    return errors


def sources() -> list[Path]:
    out: list[Path] = []
    for root in ROOTS:
        out += sorted(p for p in (REPO_ROOT / root).rglob("*") if p.suffix in (".h", ".cpp")
                      and not any(p.is_relative_to(REPO_ROOT / d) for d in GENERATED_DIRS))
    return out


def main() -> int:
    known = groups()
    errors: list[str] = []
    files = sources()
    for path in files:
        errors += check(path, known)
    if errors:
        print("Doxygen check failed:", file=sys.stderr)
        for error in errors:
            print(f"  - {error}", file=sys.stderr)
        return 1
    print(f"Doxygen OK ({len(files)} files checked).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
