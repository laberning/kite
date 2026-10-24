#!/usr/bin/env python3
"""Self-test of scripts/check-doxygen.py: each rule catches its violation, and what the rules allow
passes. Run via `make script-test`."""

from __future__ import annotations

import importlib.util
import tempfile
import unittest
from pathlib import Path

_spec = importlib.util.spec_from_file_location("check_doxygen", Path(__file__).resolve().parent / "check-doxygen.py")
doxygen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(doxygen)

HEADER = "/// @file x.h\n/// @brief Something.\n/// @ingroup kite_core\n\n#pragma once\n\n"


def run(body: str, name: str = "src/core/x.h", header: str = HEADER) -> list[str]:
    """The findings for a file called @p name (under a temporary repository root) with @p header and @p body."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        path = root / name
        path.parent.mkdir(parents=True)
        path.write_text(header + body, encoding="utf-8")
        original = doxygen.REPO_ROOT
        doxygen.REPO_ROOT = root
        try:
            return doxygen.check(path, {"kite_core", "kite_tests"})
        finally:
            doxygen.REPO_ROOT = original


class Rules(unittest.TestCase):
    def test_a_documented_header_passes(self):
        body = """namespace kite {

/// A thing.
struct Thing {
  int a{0};  ///< The first.
  /// The second.
  int b{0};
  /// Does it.
  void run();
};

/// Colours.
enum class Colour {
  RED,  ///< Red.
  /// Green.
  GREEN,
};

/// The answer.
static constexpr int ANSWER = 42;

}  // namespace kite
"""
        self.assertEqual(run(body), [])

    def test_the_file_header_needs_its_three_tags_and_a_known_group(self):
        self.assertTrue(any("@ingroup" in e for e in run("", header="/// @file x.h\n/// @brief B.\n")))
        self.assertTrue(any("@brief" in e for e in run("", header="/// @file x.h\n/// @ingroup kite_core\n")))
        self.assertTrue(any("not defined" in e for e in run("", header=HEADER.replace("kite_core", "kite_nowhere"))))

    def test_an_undocumented_type_member_enum_value_function_and_constant_are_each_found(self):
        body = """struct Thing {
  int a{0};
  void run();
};
enum class Colour {
  RED,
};
static constexpr int ANSWER = 42;
"""
        kinds = sorted(e.split("undocumented ")[1].split(":")[0] for e in run(body))
        self.assertEqual(kinds, ["constant", "enum", "enum value", "function", "member", "struct"])

    def test_what_the_rules_exempt(self):
        body = """/// A thing.
class Thing {
 public:
  virtual ~Thing() = default;
  Thing(const Thing &) = delete;
  Thing &operator=(const Thing &) = delete;
  /// Takes it.
  void take(int a);
  void take(const char *a);
  int value() const override;
};
"""
        self.assertEqual(run(body), [])

    def test_a_comment_after_a_multi_line_declaration_counts(self):
        body = """/// A thing.
struct Thing {
  int a[2]{1,
           2};  ///< Both.
};
"""
        self.assertEqual(run(body), [])

    def test_one_comment_covers_both_branches_of_an_ifdef(self):
        body = """/// The rate.
#ifdef FAST
static constexpr int RATE = 2;
#else
static constexpr int RATE = 1;
#endif
"""
        self.assertEqual(run(body), [])

    def test_function_bodies_are_not_read_as_declarations(self):
        body = """/// Does it.
inline int f(int x) {
  int y = x * 2;
  return y;
}
"""
        self.assertEqual(run(body), [])

    def test_a_source_file_needs_docs_only_for_anonymous_namespace_and_static_things(self):
        source = """namespace kite {
int open_function() { return 1; }
namespace {
int hidden() { return 2; }
}  // namespace
}  // namespace kite
"""
        errors = run(source, name="src/core/x.cpp")
        self.assertEqual(len(errors), 1)
        self.assertIn("hidden", errors[0])

    def test_a_test_source_needs_the_file_header_only(self):
        source = "namespace {\nint helper() { return 1; }\nTEST(A, B) {}\n}  // namespace\n"
        self.assertEqual(run(source, name="tests/unit/x_test.cpp"), [])
        self.assertTrue(run(source, name="tests/unit/x_test.cpp", header=""))

    def test_the_repository_itself_passes(self):
        self.assertEqual(doxygen.main(), 0)


if __name__ == "__main__":
    unittest.main()
