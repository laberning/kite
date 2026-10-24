"""PlatformIO pre-build step: put the firmware version into the build as KITE_FW_VERSION.

The version is the `fw_version` of `ready` (spec §4), and it comes from git, never from a constant
someone edits: a tagged commit `vX.Y.Z` reports `X.Y.Z`; anything else reports `0.0.0-dev+g<sha>`
(plus `.dirty` for uncommitted changes), so a build of a tag is told apart from every other.
"""

import re
import subprocess
from pathlib import Path

#: What `git describe --tags --always --dirty --match 'v[0-9]*'` prints for a tag, for a commit
#: after a tag, and for a commit with no tag at all (the abbreviated sha), each optionally dirty.
DESCRIBE_RE = re.compile(r"^(?:v(?P<tag>\d+\.\d+\.\d+)(?:-(?P<ahead>\d+)-g(?P<tag_sha>[0-9a-f]+))?|(?P<sha>[0-9a-f]+))"
                         r"(?P<dirty>-dirty)?$")


def version_from_describe(described: str) -> str:
    """The `fw_version` for the output of `git describe`; "0.0.0-dev+unknown" when it has no shape we know."""
    match = DESCRIBE_RE.match(described.strip())
    if match is None:
        return "0.0.0-dev+unknown"
    dirty = ".dirty" if match["dirty"] else ""
    if match["tag"] and not match["ahead"]:
        return match["tag"] + ("+dirty" if dirty else "")
    sha = match["tag_sha"] or match["sha"]
    base = f"{match['tag']}-dev.{match['ahead']}" if match["tag"] else "0.0.0-dev"
    return f"{base}+g{sha}{dirty}"


def describe(project: Path) -> str:
    """`git describe` in @p project, or an empty string outside a git checkout."""
    result = subprocess.run(["git", "describe", "--tags", "--always", "--dirty", "--match", "v[0-9]*"],
                            cwd=project, capture_output=True, text=True, check=False)
    return result.stdout if result.returncode == 0 else ""


try:
    Import("env")  # noqa: F821  (provided by PlatformIO's SCons)
except NameError:
    env = None  # imported by the tests

if env is not None:
    PROJECT = Path(env.subst("$PROJECT_DIR"))  # noqa: F821
    env.Append(CPPDEFINES=[("KITE_FW_VERSION", env.StringifyMacro(version_from_describe(describe(PROJECT))))])  # noqa: F821
