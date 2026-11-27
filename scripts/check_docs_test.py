#!/usr/bin/env python3
"""Self-test of scripts/check-docs-links.py, scripts/check-docs-prose.py and scripts/md_fences.py, on small
repositories made for the purpose. Run via `make script-test`."""

from __future__ import annotations

import contextlib
import importlib.util
import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPTS))
from md_fences import strip_fenced_blocks  # noqa: E402


def load(name: str, file: str):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / file)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


links = load("check_docs_links", "check-docs-links.py")
prose = load("check_docs_prose", "check-docs-prose.py")


class Repo:
    """A throwaway git repository holding @p files (path -> text), tracked, with REPO_ROOT of both scripts on it."""

    def __init__(self, files: dict[str, str], ignore: str = ""):
        self.dir = tempfile.TemporaryDirectory()
        self.root = Path(self.dir.name).resolve()
        for name, text in {**files, ".gitignore": ignore}.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        subprocess.run(["git", "add", "-A"], cwd=self.root, check=True)

    def __enter__(self):
        self.saved = (links.REPO_ROOT, prose.REPO_ROOT)
        links.REPO_ROOT = prose.REPO_ROOT = self.root
        return self

    def __exit__(self, *exc):
        links.REPO_ROOT, prose.REPO_ROOT = self.saved
        self.dir.cleanup()

    def link_errors(self) -> list[str]:
        errors: list[str] = []
        links.check(errors)
        return errors

    def prose_result(self) -> tuple[int, str]:
        err = io.StringIO()
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
            code = prose.main()
        return code, err.getvalue()


class Fences(unittest.TestCase):
    def test_fenced_blocks_are_removed_and_the_text_around_them_stays(self):
        text = "before\n```bash\n[x](gone.md)\n```\nafter\n"
        self.assertEqual(strip_fenced_blocks(text), "before\n\nafter\n")


class Links(unittest.TestCase):
    def test_a_good_repository_passes(self):
        files = {"README.md": "[d](docs/a.md#heading-one) [web](https://example.com)\n",
                 "docs/a.md": "# Heading one\n[back](../README.md)\n"}
        with Repo(files) as repo:
            self.assertEqual(repo.link_errors(), [])

    def test_a_broken_file_a_broken_anchor_and_a_link_in_a_fence(self):
        files = {"README.md": "[a](docs/missing.md) [b](docs/a.md#nope)\n```\n[c](docs/also-missing.md)\n```\n",
                 "docs/a.md": "# Real\n"}
        with Repo(files) as repo:
            errors = repo.link_errors()
        self.assertEqual(len(errors), 2)
        self.assertTrue(any("missing.md" in e for e in errors))
        self.assertTrue(any("#nope" in e for e in errors))

    def test_a_published_page_may_not_link_to_a_git_ignored_file(self):
        with Repo({"README.md": "[o](build/out.txt)\n", "build/out.txt": "x"}, ignore="build/\n") as repo:
            errors = repo.link_errors()
        self.assertEqual(len(errors), 1)
        self.assertIn("git-excluded", errors[0])


class Prose(unittest.TestCase):
    def test_clean_pages_pass(self):
        with Repo({"README.md": "# K\nIt does things.\n", "docs/a.md": "# A\nIt works.\n"}) as repo:
            self.assertEqual(repo.prose_result()[0], 0)

    def test_working_notes_and_history_are_caught_outside_fences_only(self):
        files = {"README.md": "# K\nSee analysis/plan.md.\n```\nanalysis/ok-in-a-fence.md\n```\n",
                 "docs/a.md": "# A\nThe port no longer sleeps.\n",
                 "docs/adr/0001-x.md": "# ADR\nThe port no longer sleeps, by design.\nSee AGENTS.md.\n"}
        with Repo(files) as repo:
            code, err = repo.prose_result()
        self.assertEqual(code, 1)
        self.assertIn("README.md:2", err)
        self.assertNotIn("README.md:4", err)
        self.assertIn("docs/a.md:2: narrates history", err)
        self.assertNotIn("docs/adr/0001-x.md:2", err)  # a decision record may narrate change
        self.assertIn("docs/adr/0001-x.md:3", err)  # but it may not cite git-excluded notes

    def test_a_plans_vocabulary_is_caught_in_code_and_pages_but_not_for_a_cortex_or_the_agent_notes(self):
        files = {"README.md": "# K\nShip it.\n",
                 "src/a.cpp": "// the Cortex-M4 core\n// fixed in step 12 of the plan\n// see plan §2.4 and F-6\n"
                              "// the bench check Q3 confirms it\n",
                 "src/b.h": "/// Phase 2 adds a radio. Milestone M7.\n",
                 "AGENTS.md": "Phase 1 and M7 are for the agent.\n"}
        with Repo(files) as repo:
            code, err = repo.prose_result()
        self.assertEqual(code, 1)
        self.assertNotIn("src/a.cpp:1", err)  # Cortex-M4
        self.assertIn("src/a.cpp:2", err)
        self.assertIn("src/a.cpp:3", err)
        self.assertNotIn("src/a.cpp:4", err)  # Q3 is a conformance check of the spec
        self.assertIn("src/b.h:1", err)
        self.assertNotIn("AGENTS.md", err)


if __name__ == "__main__":
    unittest.main()
