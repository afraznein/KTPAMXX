#!/usr/bin/env python3
"""Tests for support/check_ambuild_pin.py, the AMBuild pin report build_linux.sh prints.

    python3 scripts/test_check_ambuild_pin.py            # check this tree
    python3 scripts/test_check_ambuild_pin.py --selftest # prove the tests can fail
"""

import json
import sys
import types
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CHECKER = ROOT / "support" / "check_ambuild_pin.py"
CI_YML = (ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
PIN = "5b0aa725beef33c9cf6a1b00659a010c3d9120d3"
OTHER = "0123456789abcdef0123456789abcdef01234567"


class FakeDist:
    def __init__(self, direct_url, version="2.0"):
        self.version = version
        self._direct_url = direct_url

    def read_text(self, name):
        return self._direct_url if name == "direct_url.json" else None


def vcs(commit):
    return json.dumps({"url": "https://github.com/alliedmodders/ambuild.git",
                       "vcs_info": {"vcs": "git", "commit_id": commit}})


def load(source):
    module = types.ModuleType("check_ambuild_pin")
    exec(compile(source, str(CHECKER), "exec"), module.__dict__)
    return module


def run_tests(mod):
    pin = mod.read_pin(CI_YML)
    assert pin and len(pin) == 40, "ci.yml AMBUILD_SHA not found -- dead probe"
    assert mod.read_pin("env:\n  KTPHLSDK_SHA: " + PIN + "\n") is None, "read another SHA as the AMBuild pin"

    ok, lines = mod.pin_report(PIN, FakeDist(vcs(PIN)))
    assert ok and not any("WARNING" in line for line in lines), "the pinned commit was not accepted"

    ok, lines = mod.pin_report(PIN, FakeDist(vcs(OTHER)))
    assert not ok and "WARNING" in lines[0] and OTHER in lines[0], "a different commit was not flagged"

    local = json.dumps({"url": "file:///src/ambuild", "dir_info": {}})
    ok, lines = mod.pin_report(PIN, FakeDist(local))
    assert not ok and "WARNING" in lines[0], "a local-directory install was not flagged"

    ok, lines = mod.pin_report(PIN, FakeDist(None))
    assert not ok and "WARNING" in lines[0], "an install with no recorded origin was not flagged"

    ok, lines = mod.pin_report(PIN, FakeDist("{not json"))
    assert not ok and "WARNING" in lines[0], "unreadable install metadata was not flagged"

    ok, lines = mod.pin_report(PIN, None)
    assert not ok and "WARNING" in lines[0], "a missing AMBuild package was not flagged"

    ok, lines = mod.pin_report(None, FakeDist(vcs(PIN)))
    assert not ok and "WARNING" in lines[0], "an unreadable pin was not flagged"

    assert mod.main(["x", str(ROOT / "no-such-ci.yml")]) == 0, "the report must never fail the build"


def selftest(source):
    cases = [
        ("any recorded commit accepted", source.replace("if commit == pin:", "if commit:", 1)),
        ("pin read from any SHA line", source.replace(r"AMBUILD_SHA:\s*", r"\w+_SHA:\s*", 1)),
        ("missing package treated as matching",
         source.replace('return False, ["WARNING: no AMBuild', 'return True, ["WARNING: no AMBuild', 1)),
        ("installed commit read from the URL", source.replace('vcs.get("commit_id")', 'info.get("url")', 1)),
        ("missing pin treated as matching",
         source.replace('return False, ["WARNING: could not read', 'return True, ["WARNING: could not read', 1)),
    ]
    failures = []
    for label, mutated in cases:
        if mutated == source:
            failures.append(label + " (mutation did not apply)")
            continue
        try:
            run_tests(load(mutated))
        except AssertionError:
            print("PASS selftest rejects: " + label)
            continue
        failures.append(label)
    for label in failures:
        print("SELFTEST FAILED: accepted " + label, file=sys.stderr)
    if failures:
        return 1
    print("PASS %d selftest mutations, each rejected" % len(cases))
    return 0


def main():
    source = CHECKER.read_text(encoding="utf-8")
    if "--selftest" in sys.argv[1:]:
        return selftest(source)
    run_tests(load(source))
    print("PASS AMBuild pin report tests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
