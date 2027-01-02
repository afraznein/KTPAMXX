#!/usr/bin/env python3
"""Source-contract test: every hook handler in dodx is registered somewhere.

A handler that is declared and defined but never registered looks live and never
runs, and the compiler does not say so here. Run:

    python3 scripts/test_hook_handlers_registered.py            # check this tree
    python3 scripts/test_hook_handlers_registered.py --selftest # prove the gate can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "modules" / "dod" / "dodx" / "moduleconfig.cpp").read_text(encoding="utf-8")

DEFINITION = re.compile(r"^static\s+\w+\s+(DODX_On\w+)\s*\([^;{]*\)\s*\{", re.M)
REGISTRATION = re.compile(
    r"(?:->registerHook\(\s*(?:\w+,\s*)?|\bMF_RegModuleMsgBeginHandler\([^;]*,\s*)(DODX_On\w+)")


def unregistered(source: str) -> list:
    code = re.sub(r"//[^\n]*", "", source)
    handlers = set(DEFINITION.findall(code))
    registered = set(REGISTRATION.findall(code))
    assert handlers and registered, "found no handlers or no registrations -- dead probe"
    return sorted(handlers - registered)


def selftest() -> int:
    handlers = sorted(set(DEFINITION.findall(SOURCE)))
    for name in handlers:
        call = re.compile(r"[^\n]*(?:registerHook|MF_RegModuleMsgBeginHandler)\([^\n]*\b" + name + r"\b")
        for label, mutant in (
            ("removed", call.sub(lambda m: m.group(0) if "unregisterHook" in m.group(0) else "", SOURCE)),
            ("commented out", call.sub(lambda m: m.group(0) if "unregisterHook" in m.group(0) else "//" + m.group(0), SOURCE)),
        ):
            assert unregistered(mutant) == [name], f"{name}: registration {label} went unnoticed"
            print(f"rejected as required: {name} registration {label}")
    return 2 * len(handlers)


def main() -> int:
    missing = unregistered(SOURCE)
    if missing:
        print("defined but never registered: " + ", ".join(missing))
        return 1
    if "--selftest" in sys.argv[1:]:
        print(f"selftest: {selftest()} mutations rejected")
    else:
        print(f"hook handlers: all {len(set(DEFINITION.findall(SOURCE)))} registered")
    return 0


if __name__ == "__main__":
    sys.exit(main())
