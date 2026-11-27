#!/usr/bin/env python3
# Adapted from home_io_control's scripts/check-docs-prose.py: the published pages are
# README.md and docs/** (no doxygen staging), and the vendor-data rule is Home IO Control's own.
"""Prose gate for the published docs' two writing rules a link checker cannot see.

1. **Provenance.** A published page never names git-excluded working notes as the source of a
   fact: a reader cannot open them. Matched outside fenced blocks, so an example may still name a
   local path. No `docs/adr/` exemption: an ADR is a published page too.
2. **History.** The docs describe what is true now, so "used to be", "no longer" and friends are
   usually a sentence to rewrite in the present tense. `docs/adr/` is exempt: a decision record is
   about change by design.

3. **Working vocabulary.** No tracked file but the agent instructions names an
   implementation plan's phases, milestones, steps, gates or findings ("phase 2", "M7", "step 12",
   "gate A", "F-6", "plan §2.4"): those mean nothing to a reader of the repository. Applies to code
   comments and scripts as well as pages.

Both of the first two take an inline allowlist keyed by "path:substring". Run via `make docs-prose-check`,
part of `make lint`.
"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from md_fences import strip_fenced_blocks  # noqa: E402

REPO_ROOT = Path(__file__).resolve().parent.parent

PROVENANCE_RE = re.compile(r"analysis/|AGENTS\.md", re.I)
HISTORY_RE = re.compile(
    r"used to be|no longer|in a previous version|formerly|renamed from|deprecated in favou?r of|this page was",
    re.I,
)
# A plan's own vocabulary. "Cortex-M4" is not a milestone: a letter, digit or hyphen may not come before "M".
# "Q3" is not in the list: `Q<n>` names a conformance check of the 802.15.4 profile (spec §11), so a plan's
# question label cannot be told from one.
WORKING_RE = re.compile(
    r"(?<![-\w])M[0-9]+(?!\w)|\bphase [0-9]|\bstep [0-9]+\b|\bgate [AB]\b|\bF-[0-9]+\b|plan §",
    re.I,
)
WORKING_EXEMPT = ("AGENTS.md", "tests/corpus/", "scripts/check-docs-prose.py", "scripts/check_docs_test.py", "LICENSE")
ALLOWLIST: set[str] = set()  # "<repo-relative path>:<substring on the line>"


def published() -> list[Path]:
    return [REPO_ROOT / "README.md", *sorted((REPO_ROOT / "docs").rglob("*.md"))]


def tracked_text_files() -> list[Path]:
    """Every tracked file the working-vocabulary rule applies to."""
    out = subprocess.run(["git", "ls-files"], cwd=REPO_ROOT, check=True, capture_output=True, text=True).stdout
    files = []
    for name in out.splitlines():
        if name.startswith(WORKING_EXEMPT) or name in WORKING_EXEMPT:
            continue
        path = REPO_ROOT / name
        if path.suffix in {".md", ".h", ".cpp", ".py", ".sh", ".ini", ".yaml", ".yml", ".txt", ".json", ""} or name == "Makefile":
            files.append(path)
    return files


def working_vocabulary(errors: list[str]) -> int:
    """Rule 3 over every tracked text file; returns how many it read."""
    files = tracked_text_files()
    for path in files:
        rel = str(path.relative_to(REPO_ROOT))
        try:
            lines = path.read_text(encoding="utf-8").split("\n")
        except (UnicodeDecodeError, OSError):
            continue
        for n, line in enumerate(lines, 1):
            if WORKING_RE.search(line) and not any(e.startswith(f"{rel}:") and e[len(rel) + 1:] in line for e in ALLOWLIST):
                errors.append(f"{rel}:{n}: names a plan's phase, step, gate, finding or question\n      {line.strip()[:110]}")
    return len(files)


def main() -> int:
    errors: list[str] = []
    pages = published()
    read = working_vocabulary(errors)
    for page in pages:
        rel = str(page.relative_to(REPO_ROOT))
        is_adr = page.parent.name == "adr"
        for n, line in enumerate(strip_fenced_blocks(page.read_text(encoding="utf-8")).split("\n"), 1):
            if any(entry.startswith(f"{rel}:") and entry[len(rel) + 1:] in line for entry in ALLOWLIST):
                continue
            if PROVENANCE_RE.search(line):
                errors.append(f"{rel}:{n}: names git-excluded working notes as a source\n      {line.strip()[:110]}")
            if not is_adr and HISTORY_RE.search(line):
                errors.append(f"{rel}:{n}: narrates history; describe what is true now\n      {line.strip()[:110]}")
    if errors:
        print("Documentation prose check failed:", file=sys.stderr)
        for e in errors:
            print(f"  - {e}", file=sys.stderr)
        return 1
    print(f"Documentation prose OK ({len(pages)} published file(s), {read} tracked file(s) for working vocabulary).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
