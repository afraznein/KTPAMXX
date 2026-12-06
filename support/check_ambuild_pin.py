#!/usr/bin/env python3
"""Report the AMBuild in this environment against the commit CI pins.

build_linux.sh produces the binaries that ship, while CI proves the tree against
AMBUILD_SHA in .github/workflows/ci.yml. This prints which AMBuild the local build
is about to use and warns when it is not that commit. It never fails the build.

    python3 support/check_ambuild_pin.py [path/to/ci.yml]
"""

import json
import re
import sys
from pathlib import Path

PIN_RE = re.compile(r"^\s*AMBUILD_SHA:\s*([0-9a-f]{40})\s*$", re.M)


def read_pin(ci_text):
    match = PIN_RE.search(ci_text)
    return match.group(1) if match else None


def installed_commit(dist):
    """The commit pip recorded for a VCS install (PEP 610), or None."""
    if dist is None:
        return None
    raw = dist.read_text("direct_url.json")
    if not raw:
        return None
    try:
        info = json.loads(raw)
    except ValueError:
        return None
    vcs = info.get("vcs_info") or {}
    commit = vcs.get("commit_id")
    return commit if isinstance(commit, str) and commit else None


def pin_report(pin, dist):
    """Return (matches, lines). Only an installed commit equal to the pin matches."""
    if pin is None:
        return False, ["WARNING: could not read AMBUILD_SHA from ci.yml; AMBuild pin not checked."]
    if dist is None:
        return False, ["WARNING: no AMBuild package metadata found; cannot tell which AMBuild this is.",
                       "  CI builds with AMBuild " + pin + "."]

    version = dist.version or "unknown"
    commit = installed_commit(dist)
    if commit == pin:
        return True, ["AMBuild " + version + " at pinned commit " + pin + "."]

    lines = ["WARNING: AMBuild " + version + " here is "
             + ("commit " + commit if commit else "not a recorded git install")
             + ", not the commit CI builds with (" + pin + ")."]
    lines.append("  This build may differ from what CI tested. Reinstall the pinned one with:")
    lines.append("  pip install --force-reinstall 'git+https://github.com/alliedmodders/ambuild.git@" + pin + "'")
    return False, lines


def find_distribution():
    try:
        from importlib import metadata
    except ImportError:
        return None
    for name in ("AMBuild", "ambuild"):
        try:
            return metadata.distribution(name)
        except metadata.PackageNotFoundError:
            continue
    return None


def main(argv):
    ci = Path(argv[1]) if len(argv) > 1 else Path(__file__).resolve().parents[1] / ".github" / "workflows" / "ci.yml"
    try:
        pin = read_pin(ci.read_text(encoding="utf-8"))
    except OSError:
        pin = None
    _, lines = pin_report(pin, find_distribution())
    for line in lines:
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
