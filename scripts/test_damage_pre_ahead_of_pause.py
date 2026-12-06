#!/usr/bin/env python3
"""Source-contract test: dod_damage_pre fires while dodx stats are paused.

dod_damage_pre is a gameplay hook: KTPGrenadeDamage returns a reduced value and
dodx heals the victim back by the difference. Client_Health_End used to return
on !isModuleActive() before it reached the forward, so every stats pause
(KTPMatchHandler's pre-live wait, each round freeze, the stretch after a
.testmatch) also switched the grenade reduction off.

The handler now reads the pause once, fires the forward either way, and returns
before the stats writes when paused. These checks hold that order: no pause
return ahead of the forward, a pause return after it, and every stats write
ahead of that return guarded by the pause itself. Run:

    python3 scripts/test_damage_pre_ahead_of_pause.py            # check this tree
    python3 scripts/test_damage_pre_ahead_of_pause.py --selftest # prove the checks can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "modules" / "dod" / "dodx" / "usermsg.cpp").read_text(encoding="utf-8").replace("\r", "")

HANDLER = "Client_Health_End"
PRE_FORWARD = re.compile(r"MF_ExecuteForward\s*\(\s*iFDamagePre\b")
PAUSE_TERM = r"(?:statsActive|isModuleActive\s*\(\s*\))"
PAUSE_RETURN = re.compile(r"if\s*\(\s*!\s*" + PAUSE_TERM + r"\s*\)\s*return\s*;")
STATS_WRITES = re.compile(
    r"\b(?:saveHit|saveShot|saveKill|reportKill|DODX_FlushPendingKill)\s*\("
    r"|g_killHold\s*\.\s*hold\s*\("
    r"|MF_ExecuteForward\s*\(\s*(?:iFDamage|iFDeath)\b"
)


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def handler_body(source: str) -> str:
    match = re.search(r"\nvoid\s+" + HANDLER + r"\s*\([^;{]*\)\s*\{", source)
    assert match, f"{HANDLER} definition not found -- dead probe"
    depth = 0
    for index in range(match.end() - 1, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return strip_comments(source[match.end() : index])
    raise AssertionError(f"{HANDLER} has no closing brace -- dead probe")


def pause_flag_is_live(body: str) -> None:
    assign = re.search(r"\bstatsActive\s*=\s*([^;]+);", body)
    if "statsActive" in body:
        assert assign, "statsActive is used but never assigned -- dead probe"
        assert re.fullmatch(r"\s*isModuleActive\s*\(\s*\)\s*", assign.group(1)), (
            f"statsActive is assigned {assign.group(1).strip()!r}, not isModuleActive(); "
            "the pause would no longer gate the stats writes"
        )


def check_order(source: str) -> None:
    body = handler_body(source)
    pause_flag_is_live(body)

    forward = PRE_FORWARD.search(body)
    assert forward, f"{HANDLER} no longer fires dod_damage_pre -- dead probe"

    early = [m for m in PAUSE_RETURN.finditer(body) if m.start() < forward.start()]
    assert not early, (
        f"{HANDLER} returns on the stats pause before dod_damage_pre; "
        "grenade damage reduction would switch off whenever stats are paused"
    )

    gate = next((m for m in PAUSE_RETURN.finditer(body) if m.start() > forward.start()), None)
    assert gate, (
        f"{HANDLER} has no stats-pause return after dod_damage_pre; "
        "a paused server would book hits, kills and client_damage"
    )

    writes = list(STATS_WRITES.finditer(body))
    assert any(m.start() > gate.end() for m in writes), (
        f"{HANDLER} has no stats write after the pause return -- dead probe"
    )
    for write in writes:
        if write.start() > gate.end():
            continue
        statement_start = max(body.rfind(c, 0, write.start()) for c in ";{}")
        lead = body[statement_start + 1 : write.start()]
        assert re.search(r"\bif\s*\([^)]*\b" + PAUSE_TERM, lead), (
            f"{HANDLER} makes the stats write {write.group(0)!r} ahead of the pause return "
            "without checking the pause"
        )


def test_damage_pre_runs_while_stats_are_paused() -> None:
    check_order(SOURCE)


def mutate(old: str, new: str) -> str:
    assert SOURCE.count(old) == 1, f"selftest anchor not found exactly once: {old!r}"
    return SOURCE.replace(old, new, 1)


def selftest() -> int:
    cases = [
        ("the old pause return at the top of the handler",
         mutate("\tconst bool statsActive = isModuleActive();\n",
                "\tconst bool statsActive = isModuleActive();\n\tif ( !isModuleActive() )\n\t\treturn;\n")),
        ("the pause return moved ahead of the forward",
         mutate("\tint effectiveDamage = damage;\n",
                "\tif ( !statsActive )\n\t\treturn;\n\tint effectiveDamage = damage;\n")),
        ("no pause return after the forward",
         mutate("\tif ( !statsActive )\n\t\treturn;\n", "")),
        ("the melee shot booked while paused",
         mutate("if ( statsActive && weaponData[weapon].melee )", "if ( weaponData[weapon].melee )")),
        ("the pause flag pinned on",
         mutate("const bool statsActive = isModuleActive();", "const bool statsActive = true;")),
        ("the forward removed",
         mutate("MF_ExecuteForward(iFDamagePre,", "MF_ExecuteForward(iFDamage,")),
    ]

    failures = []
    for label, mutated in cases:
        try:
            check_order(mutated)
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
    print(f"PASS {len(tests)} dod_damage_pre pause-order contract tests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
