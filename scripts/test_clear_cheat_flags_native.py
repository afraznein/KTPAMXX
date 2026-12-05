#!/usr/bin/env python3
"""Source-contract test: dodx_clear_user_cheat_flags clears god and notarget, and is reachable.

The engine's `god` and `notarget` console commands toggle FL_GODMODE and
FL_NOTARGET and check sv_cheats only when toggled, so a flag set during
practice mode outlives `sv_cheats 0`. Extension mode has no fun or engine
module, so a plugin can only clear them through this dodx native.

These check the native clears exactly those two flags behind the usual player
check, is in the native table under the name the include declares, and that the
include tells callers the module must be fielded before a plugin calls it.
Behaviour needs a live server. Run:

    python3 scripts/test_clear_cheat_flags_native.py            # check this tree
    python3 scripts/test_clear_cheat_flags_native.py --selftest # prove the checks can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
NBASE = (ROOT / "modules" / "dod" / "dodx" / "NBase.cpp").read_text(encoding="utf-8").replace("\r", "")
INC = (ROOT / "plugins" / "include" / "dodx.inc").read_text(encoding="utf-8").replace("\r", "")

NATIVE = "dodx_clear_user_cheat_flags"


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def native_body(source: str) -> str:
    match = re.search(r"static\s+cell\s+AMX_NATIVE_CALL\s+" + NATIVE + r"\s*\([^)]*\)\s*\{", source)
    assert match, f"{NATIVE} definition not found"
    depth = 0
    for index in range(match.end() - 1, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return strip_comments(source[match.end() : index])
    raise AssertionError(f"{NATIVE} has no closing brace -- dead probe")


def check_native(nbase: str, inc: str) -> None:
    body = native_body(nbase)
    assert re.search(r"\bCHECK_PLAYER\s*\(\s*index\s*\)", body), f"{NATIVE} skips CHECK_PLAYER"

    writes = re.findall(r"v\.flags\s*([&|^]?=)\s*([^;]+);", body)
    assert len(writes) == 1, f"{NATIVE} should make exactly one write to v.flags, found {writes!r}"
    op, value = writes[0]
    assert op == "&=", f"{NATIVE} writes v.flags with {op!r}; it must only clear bits"
    mask = re.fullmatch(r"~\s*\(\s*([\w\s|]+)\)\s*", value)
    assert mask, f"{NATIVE} clears with {value.strip()!r}, not ~(<flags>)"
    flags = {f.strip() for f in mask.group(1).split("|")}
    assert flags == {"FL_GODMODE", "FL_NOTARGET"}, (
        f"{NATIVE} clears {sorted(flags)}, expected exactly FL_GODMODE and FL_NOTARGET"
    )

    table = re.findall(r'\{\s*"(\w+)"\s*,\s*(\w+)\s*\}', strip_comments(nbase))
    assert (NATIVE, NATIVE) in table, f"{NATIVE} is not in the native table under its own name"

    decl = re.search(r"^native\s+" + NATIVE + r"\s*\(\s*id\s*\)\s*;", inc, re.M)
    assert decl, f"{NATIVE} is not declared as native {NATIVE}(id) in dodx.inc"
    start = inc.rfind("/**", 0, decl.start())
    doc = inc[start : decl.start()]
    assert start >= 0 and "*/" in doc, f"no doc block above {NATIVE}"
    assert "fails to load" in doc and "fielded first" in doc, (
        f"{NATIVE}'s doc no longer warns that the module must be fielded before a plugin calls it"
    )


def test_native_contract() -> None:
    check_native(NBASE, INC)


def mutate(source: str, old: str, new: str) -> str:
    assert source.count(old) == 1, f"selftest anchor not found exactly once: {old!r}"
    return source.replace(old, new, 1)


def selftest() -> int:
    flags_line = "pPlayer->pEdict->v.flags &= ~(FL_GODMODE | FL_NOTARGET);"
    table_line = '{"dodx_clear_user_cheat_flags", dodx_clear_user_cheat_flags},'
    cases = [
        ("notarget left set", mutate(NBASE, flags_line, "pPlayer->pEdict->v.flags &= ~(FL_GODMODE);"), INC),
        ("the flags set instead of cleared",
         mutate(NBASE, flags_line, "pPlayer->pEdict->v.flags |= (FL_GODMODE | FL_NOTARGET);"), INC),
        ("an extra flag cleared",
         mutate(NBASE, flags_line, "pPlayer->pEdict->v.flags &= ~(FL_GODMODE | FL_NOTARGET | FL_CLIENT);"), INC),
        ("no player check", mutate(NBASE, "\tCHECK_PLAYER(index);\n\n\tCPlayer* pPlayer = GET_PLAYER_POINTER_I(index);\n"
                                          "\tif (!pPlayer->pEdict || !pPlayer->pEdict->pvPrivateData)\n\t\treturn 0;\n\n"
                                          "\tpPlayer->pEdict->v.flags &=",
                                   "\n\tCPlayer* pPlayer = GET_PLAYER_POINTER_I(index);\n"
                                   "\tif (!pPlayer->pEdict || !pPlayer->pEdict->pvPrivateData)\n\t\treturn 0;\n\n"
                                   "\tpPlayer->pEdict->v.flags &="), INC),
        ("the native missing from the table", mutate(NBASE, "\t" + table_line + "\n", ""), INC),
        ("the table entry commented out", mutate(NBASE, "\t" + table_line, "\t// " + table_line), INC),
        ("the table name misspelled",
         mutate(NBASE, table_line, '{"dodx_clear_user_cheatflags", dodx_clear_user_cheat_flags},'), INC),
        ("the include declaration missing", NBASE, mutate(INC, "native dodx_clear_user_cheat_flags(id);", "")),
        ("the field-first warning dropped", NBASE,
         mutate(INC, " * New native: a plugin that calls it fails to load on a server whose dodx does not\n"
                     " * register it, so the module has to be fielded first.\n", "")),
    ]

    failures = []
    for label, nbase, inc in cases:
        try:
            check_native(nbase, inc)
        except AssertionError:
            print(f"PASS selftest rejects: {label}")
            continue
        failures.append(f"accepted a tree with {label}")

    for failure in failures:
        print(f"SELFTEST FAILED: {failure}", file=sys.stderr)
    if failures:
        return 1
    print(f"PASS {len(cases)} selftest mutations, each rejected")
    return 0


def main() -> int:
    if "--selftest" in sys.argv[1:]:
        return selftest()

    tests = [value for name, value in sorted(globals().items()) if name.startswith("test_")]
    for test in tests:
        test()
        print(f"PASS {test.__name__}")
    print(f"PASS {len(tests)} {NATIVE} contract tests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
