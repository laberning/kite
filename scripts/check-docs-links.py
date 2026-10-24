#!/usr/bin/env python3
# Adapted from home_io_control's scripts/check-docs-links.py: the cross-link checks only.
# Kite has no doxygen staging, so the staging invariants (labels, subpage trees, INPUT) are not copied.
"""Every relative link in the repository's tracked Markdown resolves.

- A relative link points at a file or directory that exists (a git-ignored target, such as a
  build output, is skipped).
- A `#fragment` names a heading of its target page, by GitHub's anchor rule.
- A published page (README.md, docs/**) does not link into git-excluded territory, which a
  reader of the repository cannot open.
- A GitHub link to this repository's own blob or tree names a tracked path.

Run via `make docs-link-check`, part of `make lint`.
"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from md_fences import strip_fenced_blocks  # noqa: E402

REPO_ROOT = Path(__file__).resolve().parent.parent
LINK_RE = re.compile(r"\]\(([^)\s]+)\)")
_GITHUB_SELF_RE = re.compile(r"https://github\.com/laberning/kite/(blob|tree)/[^/]+/([^)#\s]+)")


def _git(*args: str) -> list[str]:
    out = subprocess.run(["git", *args], cwd=REPO_ROOT, check=True, capture_output=True, text=True).stdout
    return [line for line in out.splitlines() if line]


def _rel(p: Path) -> str:
    return str(p.relative_to(REPO_ROOT))


def _is_published(md: Path) -> bool:
    return md == REPO_ROOT / "README.md" or (REPO_ROOT / "docs") in md.parents


def _is_gitignored(path: Path) -> bool:
    return subprocess.run(["git", "check-ignore", "-q", str(path)], cwd=REPO_ROOT, check=False).returncode == 0


def heading_slugs(text: str) -> set[str]:
    """GitHub's anchor for each heading: lower case, punctuation dropped, spaces to hyphens."""
    slugs = set()
    for line in strip_fenced_blocks(text).splitlines():
        if line.startswith("#"):
            heading = line.lstrip("#").strip()
            slugs.add(re.sub(r"[^\w\s-]", "", heading).strip().lower().replace(" ", "-"))
    return slugs


def check(errors: list[str]) -> int:
    tracked_paths = set(_git("ls-files"))
    docs = sorted(REPO_ROOT / p for p in _git("ls-files", "*.md"))
    for md in docs:
        text = strip_fenced_blocks(md.read_text(encoding="utf-8"))
        for link in LINK_RE.findall(text):
            gh = _GITHUB_SELF_RE.match(link)
            if gh:
                if not any(p == gh.group(2) or p.startswith(gh.group(2).rstrip("/") + "/") for p in tracked_paths):
                    errors.append(f"{_rel(md)}: GitHub link to '{gh.group(2)}', which is not tracked")
                continue
            if link.startswith(("http://", "https://", "mailto:")):
                continue
            target, _, fragment = link.partition("#")
            resolved = (md.parent / target).resolve() if target else md
            if target and not resolved.exists():
                if not _is_gitignored(resolved):
                    errors.append(f"{_rel(md)}: broken link to '{target}'")
                continue
            if target and _is_published(md) and _is_gitignored(resolved):
                errors.append(f"{_rel(md)}: links to '{target}', which is git-excluded and never published")
                continue
            if fragment and resolved.suffix == ".md" and fragment not in heading_slugs(resolved.read_text()):
                errors.append(f"{_rel(md)}: broken anchor '#{fragment}' in link to '{target or md.name}'")
    return len(docs)


def main() -> int:
    errors: list[str] = []
    n = check(errors)
    if errors:
        print("Documentation check failed:", file=sys.stderr)
        for e in errors:
            print(f"  - {e}", file=sys.stderr)
        return 1
    print(f"Documentation links OK ({n} file(s) checked).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
