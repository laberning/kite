"""Self-test for scripts/loader_version.py: python3 scripts/loader_version_test.py

Holds the (version, hash) pair of the released loader. A change to the loader's sources or its layout changes the hash;
the loader is never updated on a board, so the change must come with a new version in loader/loader_version.h.
"""

import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import loader_version  # noqa: E402

#: The version and the hash of the loader's sources that carry it. Change both, together, with a change to the loader.
RELEASED_VERSION = "1.0.0"
RELEASED_SOURCES_SHA256 = "fd0e92d2fedcccb9f60cc981bab270d29f9c27f2b6b904fb80db8770d0b20bd7"


class LoaderVersion(unittest.TestCase):
    def test_the_version_is_a_plain_semantic_version(self):
        self.assertRegex(loader_version.version(), r"^\d+\.\d+\.\d+$")

    def test_a_changed_loader_has_a_new_version(self):
        version, digest = loader_version.version(), loader_version.sources_hash()
        if version == RELEASED_VERSION and digest != RELEASED_SOURCES_SHA256:
            self.fail("the loader's sources or layout changed but its version is still " + version + ": bump kLoaderVersion in "
                      "loader/loader_version.h, then set RELEASED_VERSION and RELEASED_SOURCES_SHA256 in this file to the new "
                      f"version and {digest} (the loader never changes on a board, so its version says which code it is)")

    def test_a_new_version_is_recorded_here(self):
        version, digest = loader_version.version(), loader_version.sources_hash()
        if version != RELEASED_VERSION:
            self.fail(f"loader/loader_version.h says {version}: set RELEASED_VERSION to it and RELEASED_SOURCES_SHA256 to {digest}")


class Hash(unittest.TestCase):
    def tree(self, tmp):
        root = Path(tmp)
        (root / "loader").mkdir()
        (root / "loader" / "loader_version.h").write_text('kLoaderVersion = "1.0.0";')
        (root / "loader" / "a.cpp").write_text("a")
        for name in loader_version.SHARED:
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            if not path.suffix:
                path.mkdir(exist_ok=True)
                path = path / "x.h"
            path.write_text(name)
        return root

    def test_a_changed_source_or_layout_changes_the_hash_and_the_version_header_does_not(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = self.tree(tmp)
            before = loader_version.sources_hash(root)
            (root / "loader" / "loader_version.h").write_text('kLoaderVersion = "1.0.1";')
            self.assertEqual(loader_version.sources_hash(root), before)
            (root / "loader" / "a.cpp").write_text("changed")
            self.assertNotEqual(loader_version.sources_hash(root), before)

    def test_a_shared_file_the_loader_includes_is_covered(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = self.tree(tmp)
            before = loader_version.sources_hash(root)
            (root / "src/core/codec/x.h").write_text("changed")
            self.assertNotEqual(loader_version.sources_hash(root), before)

    def test_the_real_tree_covers_every_listed_shared_file(self):
        for name in loader_version.SHARED:
            self.assertTrue((loader_version.ROOT / name).exists(), name)

    def test_the_hash_covers_every_file_the_loader_build_compiles_or_includes(self):
        # The sources of platformio.ini `[loader]` (build_src_filter, relative to src/) and every quoted include they
        # reach through the section's -I directories, followed without the preprocessor: a file behind an #if counts.
        root = loader_version.ROOT.resolve()
        section = re.search(r"^\[loader\]\n(.*?)(?=^\[)", (root / "platformio.ini").read_text(), re.M | re.S).group(1)
        dirs = [root / d for d in re.findall(r"-I(\S+)", section) if "$" not in d]
        todo = []
        for entry in re.findall(r"\+<([^>]+)>", section):
            path = (root / "src" / entry).resolve()
            todo += sorted(path.rglob("*.cpp")) if path.is_dir() else [path]
        seen = set()
        while todo:
            path = todo.pop()
            if path in seen:
                continue
            seen.add(path)
            for name in re.findall(r'^\s*#\s*include\s+"([^"]+)"', path.read_text(), re.M):
                found = [d / name for d in [path.parent, *dirs] if (d / name).is_file()]
                todo += [found[0].resolve()] if found else []  # unresolved: a SoftDevice or device header
        self.assertGreater(len(seen), 20)
        covered = {p.resolve() for p in loader_version.source_files(root)} | {root / "loader" / "loader_version.h"}
        self.assertEqual(sorted(str(p.relative_to(root)) for p in seen - covered), [])


if __name__ == "__main__":
    unittest.main()
