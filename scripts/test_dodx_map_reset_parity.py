#!/usr/bin/env python3
"""Source-contract test: dodx's activate path resets everything its changelevel hook does.

DODX_OnChangelevel hangs on PF_changelevel_I, which only the game DLL's own
pfnChangeLevel reaches. A console changelevel, map or restart (an admin
changemap, an rcon changelevel, a plugin watchdog) goes straight to
SV_InactivateClients and never runs it. DODX_OnSV_ActivateServer runs on every
map, so whatever the changelevel hook clears must also be cleared, or re-armed,
there -- directly or in a static helper it calls. The grenade attribution pool
was the one that was not: a surviving entry stamped on the old map's clock
outranks every new entry on the same edict and books damage to the wrong player.

Each statement in DODX_OnChangelevel after its invalid-map guard is either a
call (which the activate path must also make) or an assignment (whose target
the activate path must also assign). Anything else fails as unclassified, so a
new kind of reset cannot slip past the test unread. Run:

    python3 scripts/test_dodx_map_reset_parity.py            # check this tree
    python3 scripts/test_dodx_map_reset_parity.py --selftest # prove the checks can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
SOURCE_PATH = ROOT / "modules" / "dod" / "dodx" / "moduleconfig.cpp"
SOURCE = SOURCE_PATH.read_text(encoding="utf-8").replace("\r", "")

CHANGELEVEL = "DODX_OnChangelevel"
ACTIVATE = "DODX_OnSV_ActivateServer"
HELPER_DEPTH = 3


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def function_body(source: str, name: str):
    """Body of the static definition of name, or None when it has no static definition here."""
    match = re.search(r"\nstatic\s+\w+\s+" + re.escape(name) + r"\s*\([^;{]*\)\s*\{", source)
    if not match:
        return None
    depth = 0
    for index in range(match.end() - 1, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return strip_comments(source[match.end() : index])
    raise AssertionError(f"{name} has no closing brace -- dead probe")


def required_body(source: str, name: str) -> str:
    body = function_body(source, name)
    assert body is not None, f"{name} definition not found -- dead probe"
    return body


def activate_closure(source: str) -> str:
    """The activate hook plus every static helper in this file it reaches by direct call."""
    seen = {ACTIVATE}
    bodies = [required_body(source, ACTIVATE)]
    frontier = list(bodies)
    for _ in range(HELPER_DEPTH):
        next_frontier = []
        for body in frontier:
            for name in re.findall(r"(?<![\w.>])([A-Za-z_]\w*)\s*\(", body):
                if name in seen:
                    continue
                seen.add(name)
                helper = function_body(source, name)
                if helper is not None:
                    bodies.append(helper)
                    next_frontier.append(helper)
        frontier = next_frontier
    return "\n".join(bodies)


def changelevel_resets(source: str):
    body = required_body(source, CHANGELEVEL)
    guard = re.compile(r"if\s*\([^{}]*\)\s*\{[^{}]*\breturn\s*;[^{}]*\}")
    assert guard.search(body), f"{CHANGELEVEL} invalid-map guard not found -- dead probe"
    body = guard.sub("", body, count=1)
    resets = []
    for statement in (part.strip() for part in body.split(";")):
        if not statement or "callNext" in statement:
            continue
        assign = re.fullmatch(r"([A-Za-z_][\w.\->]*)\s*=(?!=)\s*.+", statement, flags=re.S)
        call = re.fullmatch(r"([A-Za-z_][\w.\->]*)\s*\(.*\)", statement, flags=re.S)
        if assign:
            resets.append(("assign", assign.group(1)))
        elif call:
            resets.append(("call", call.group(1)))
        else:
            raise AssertionError(
                f"{CHANGELEVEL} has a statement this test cannot classify: {statement!r} "
                "-- teach the test what its activate-path equivalent is"
            )
    assert resets, f"{CHANGELEVEL} yielded no resets -- dead probe"
    return resets


def satisfied(closure: str, kind: str, target: str) -> bool:
    lead = r"(?<![\w.>])" + re.escape(target)
    if kind == "assign":
        return re.search(lead + r"\s*=(?!=)", closure) is not None
    return re.search(lead + r"\s*\(", closure) is not None


def check_parity(source: str) -> None:
    closure = activate_closure(source)
    missing = [f"{target} ({kind})" for kind, target in changelevel_resets(source)
               if not satisfied(closure, kind, target)]
    assert not missing, (
        f"{CHANGELEVEL} resets {', '.join(missing)} but {ACTIVATE} does not; "
        "a console changelevel/map/restart skips the former, so this state survives the map"
    )


def check_grenade_pool_cleared_on_activate(source: str) -> None:
    # Named on its own so the regression reads as itself, not as a generic parity miss.
    assert satisfied(activate_closure(source), "call", "g_grenades.clear"), (
        f"{ACTIVATE} no longer clears g_grenades; a stale entry outranks new ones on its edict"
    )


def test_changelevel_resets_are_repeated_on_activate() -> None:
    check_parity(SOURCE)


def test_grenade_pool_cleared_on_activate() -> None:
    check_grenade_pool_cleared_on_activate(SOURCE)


def replace_once_in(function: str, old: str, new: str) -> str:
    definition = re.search(r"\nstatic\s+\w+\s+" + re.escape(function) + r"\s*\([^;{]*\)\s*\{", SOURCE)
    assert definition, f"selftest anchor not found: {function}"
    start = definition.start()
    end = SOURCE.find("\n}\n", start)
    assert end > start, f"selftest anchor not found: {function}"
    region = SOURCE[start:end]
    assert region.count(old) == 1, f"selftest anchor not found in {function}: {old!r}"
    return SOURCE[:start] + region.replace(old, new, 1) + SOURCE[end:]


def selftest() -> int:
    cases = [
        ("the grenade pool no longer cleared on activate",
         check_parity,
         replace_once_in(ACTIVATE, "\tg_grenades.clear();\n", "")),
        ("the grenade pool no longer cleared on activate (named check)",
         check_grenade_pool_cleared_on_activate,
         replace_once_in(ACTIVATE, "\tg_grenades.clear();\n", "")),
        ("the grenade entity tracker no longer cleared on activate",
         check_parity,
         replace_once_in(ACTIVATE, "\tDODX_ClearGrenadeEntityTracker();\n", "")),
        ("the CP table no longer cleared by the entity scan the activate hook calls",
         check_parity,
         replace_once_in("DODX_InitCPFromEntities", "\tmObjects.Clear();\n", "")),
        ("CP identity no longer forgotten by the re-arm the activate hook calls",
         check_parity,
         replace_once_in("DODX_ArmCPIdentityResolve", "\tDODX_ForgetCPIdentity();\n", "")),
        ("the first-edict pointer no longer re-armed on activate",
         check_parity,
         replace_once_in(ACTIVATE, "\t\t\tg_pFirstEdict = pWorld;\n", "")),
        ("a new changelevel-only clear",
         check_parity,
         replace_once_in(CHANGELEVEL, "\tg_grenades.clear();\n",
                         "\tg_grenades.clear();\n\tg_someNewPerMapPool.clear();\n")),
        ("a new changelevel-only assignment",
         check_parity,
         replace_once_in(CHANGELEVEL, "\tg_grenades.clear();\n",
                         "\tg_grenades.clear();\n\tg_someNewPerMapStamp = 0.0f;\n")),
        ("a changelevel statement the test cannot classify",
         check_parity,
         replace_once_in(CHANGELEVEL, "\tg_grenades.clear();\n",
                         "\tg_grenades.clear();\n\tdelete g_someNewPerMapThing;\n")),
    ]

    failures = []
    for label, check, mutated in cases:
        if mutated == SOURCE:
            failures.append(f"mutation did not apply: {label}")
            continue
        try:
            check(mutated)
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
    print(f"PASS {len(tests)} dodx map-reset parity contract tests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
