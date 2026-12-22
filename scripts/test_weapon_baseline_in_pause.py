#!/usr/bin/env python3
"""Source-contract tests: a paused usercmd still moves DODX's weapon baseline.

scripts/test_weapon_diff.cpp covers KTPFollowWeapons, but it mirrors the PreThink
hook's paused branch, so it cannot notice the real hook losing the call. These
assert that both PreThink paths follow the weapons, without reporting, before the
paused branch returns. Only the extension-mode path runs on the fleet. Run:

    python3 scripts/test_weapon_baseline_in_pause.py            # check this tree
    python3 scripts/test_weapon_baseline_in_pause.py --selftest # prove the gate can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
DODX = ROOT / "modules" / "dod" / "dodx"
MODULECONFIG = (DODX / "moduleconfig.cpp").read_text(encoding="utf-8")
CMISC = (DODX / "CMisc.cpp").read_text(encoding="utf-8")

EXT_PRETHINK = "static void DODX_OnPlayerPreThink(IVoidHookChain<edict_t *, float> *chain, edict_t *pEntity, float time)"
MM_PRETHINK = "void PlayerPreThink_Post(edict_t *pEntity)"
WEAPONS_CHECK = "void CPlayer::WeaponsCheck(bool live)"
PLAYER_PRETHINK = "void CPlayer::PreThink()"
FOLLOW = "pPlayer->WeaponsCheck(false);"
FORWARD_LIVE = "KTPFollowWeapons(wpns_bitfield, pEdict->v.weapons, live,"


def strip_comments(source: str) -> str:
    """Blank // comments, so a commented-out call does not count as one."""
    return re.sub(r"//[^\n]*", "", source)


def block_at(source: str, brace: int) -> str:
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1 : index]
    raise AssertionError("missing closing brace")


def body_span(source: str, signature: str) -> tuple:
    match = re.search(re.escape(signature) + r"\s*\{", source)
    assert match, f"missing definition: {signature} -- dead probe"
    return match.end(), match.end() + len(block_at(source, match.end() - 1))


def definition_body(source: str, signature: str) -> str:
    start, end = body_span(source, signature)
    return source[start:end]


def check_paused_branch(mc: str, signature: str, leave: str, path: str) -> None:
    body = strip_comments(definition_body(mc, signature))
    gate = re.search(r"if\s*\(\s*!\s*isModuleActive\s*\(\s*\)\s*\)\s*\{", body)
    assert gate, (
        f"the {path} PreThink has no braced !isModuleActive() branch, so a paused "
        "usercmd cannot be following the weapons."
    )
    branch = block_at(body, gate.end() - 1)
    out = branch.find(leave)
    assert out >= 0, f"the {path} paused branch no longer leaves with {leave} -- dead probe"
    follow = branch.find(FOLLOW)
    assert 0 <= follow < out, (
        f"the {path} paused branch returns without {FOLLOW} A freeze respawn then reads "
        "as a pickup and a drop on the first live usercmd."
    )


def check_live_flag_reaches_the_diff(cmisc: str) -> None:
    assert FORWARD_LIVE in strip_comments(definition_body(cmisc, WEAPONS_CHECK)), (
        "CPlayer::WeaponsCheck no longer hands its live flag to KTPFollowWeapons, so a "
        "paused usercmd would report."
    )
    assert "WeaponsCheck(true);" in strip_comments(definition_body(cmisc, PLAYER_PRETHINK)), (
        "CPlayer::PreThink no longer reports weapon changes, so the forward is dead."
    )


def run_checks(mc: str, cmisc: str) -> int:
    checks = (
        lambda: check_paused_branch(mc, EXT_PRETHINK, "return;", "extension-mode"),
        lambda: check_paused_branch(mc, MM_PRETHINK, "RETURN_META(MRES_IGNORED);", "Metamod"),
        lambda: check_live_flag_reaches_the_diff(cmisc),
    )
    for check in checks:
        check()
    return len(checks)


def in_body(source: str, signature: str, old: str, new: str) -> str:
    start, end = body_span(source, signature)
    return source[:start] + source[start:end].replace(old, new, 1) + source[end:]


def mutations():
    ext_line = "\t\t" + FOLLOW + "\n"
    yield "ext follow removed", in_body(MODULECONFIG, EXT_PRETHINK, ext_line, ""), CMISC
    yield "ext follow commented out", in_body(
        MODULECONFIG, EXT_PRETHINK, ext_line, "\t\t// " + FOLLOW + "\n"), CMISC
    yield "ext follow moved behind the return", in_body(
        MODULECONFIG, EXT_PRETHINK, ext_line + "\t\treturn;\n", "\t\treturn;\n" + ext_line), CMISC
    yield "ext paused branch reports", in_body(
        MODULECONFIG, EXT_PRETHINK, FOLLOW, "pPlayer->WeaponsCheck(true);"), CMISC
    yield "metamod follow removed", in_body(MODULECONFIG, MM_PRETHINK, ext_line, ""), CMISC
    yield "live flag dropped", MODULECONFIG, CMISC.replace(
        FORWARD_LIVE, FORWARD_LIVE.replace("live,", "true,"), 1)
    yield "live report dropped", MODULECONFIG, in_body(
        CMISC, PLAYER_PRETHINK, "\tWeaponsCheck(true);\n", "")


def selftest() -> int:
    rejected = 0
    for name, mc, cmisc in mutations():
        assert (mc, cmisc) != (MODULECONFIG, CMISC), (
            f"mutation {name!r} did not change the source -- its anchor is stale"
        )
        try:
            run_checks(mc, cmisc)
        except AssertionError as error:
            assert "dead probe" not in str(error), f"mutation {name!r} hit a dead probe: {error}"
            print(f"rejected as required: {name}")
            rejected += 1
            continue
        raise AssertionError(f"mutation {name!r} passed every check")
    return rejected


def main() -> int:
    count = run_checks(MODULECONFIG, CMISC)
    if "--selftest" in sys.argv[1:]:
        print(f"selftest: {selftest()} mutations rejected")
    else:
        print(f"weapon baseline in pause: {count} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
