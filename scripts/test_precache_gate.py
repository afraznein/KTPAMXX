#!/usr/bin/env python3
"""Source-contract test for the extension-mode ss_loading precache gate.

PF_precache_model_I_RH runs plugin_precache and hands every queued file to
ENGINE_FORCE_UNMODIFIED on the first precache after SV_InactivateClients_RH
re-arms it. The game can precache during changelevel teardown, while the server
is still ss_active, and PF_ForceUnmodified then Host_Errors. So that work must
happen only when RehldsData->GetState() == ss_loading (CLAUDE.md, "Extension
mode: plugin_precache must only run while the map is loading").

The Tier-2 suite does not reproduce teardown-time precache, so this reads the
source and asserts the gate's shape. Run:

    python3 scripts/test_precache_gate.py            # check this tree
    python3 scripts/test_precache_gate.py --selftest # prove the gate can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
META_API = (ROOT / "amxmodx" / "meta_api.cpp").read_text(encoding="utf-8").replace("\r", "")

SIGNATURE = "static int PF_precache_model_I_RH(IRehldsHook_PF_precache_model_I *chain, const char *s)\n{"
STATE_TEST = r"RehldsData\s*->\s*GetState\s*\(\s*\)\s*==\s*ss_loading"


def block_after(source: str, start: int) -> tuple:
    """Return (begin, end) of the brace block opening at or after start."""
    brace = source.find("{", start)
    assert brace >= 0, "missing opening brace -- dead probe"
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return brace + 1, index
    raise AssertionError("missing closing brace -- dead probe")


def function_body(source: str) -> str:
    start = source.find(SIGNATURE)
    assert start >= 0, "PF_precache_model_I_RH definition not found -- dead probe"
    begin, end = block_after(source, start + len(SIGNATURE) - 1)
    return source[begin:end]


def split_top_level(condition: str, operator: str) -> list:
    parts, depth, last = [], 0, 0
    index = 0
    while index < len(condition):
        char = condition[index]
        if char == "(":
            depth += 1
        elif char == ")":
            depth -= 1
        elif depth == 0 and condition.startswith(operator, index):
            parts.append(condition[last:index].strip())
            index += len(operator)
            last = index
            continue
        index += 1
    parts.append(condition[last:].strip())
    return parts


def unwrap(term: str) -> str:
    term = term.strip()
    while term.startswith("(") and term.endswith(")"):
        inner = term[1:-1]
        depth = 0
        balanced = True
        for char in inner:
            depth += char == "("
            depth -= char == ")"
            if depth < 0:
                balanced = False
                break
        if not balanced or depth != 0:
            break
        term = inner.strip()
    return term


def gate_condition(body: str) -> tuple:
    """Return (condition text, start of the if, gated block begin, end)."""
    match = re.search(r"if\s*\(", body)
    assert match, "no if statement in PF_precache_model_I_RH -- dead probe"
    for match in re.finditer(r"if\s*\(", body):
        depth, index = 1, match.end()
        while depth:
            depth += body[index] == "("
            depth -= body[index] == ")"
            index += 1
        condition = body[match.end() : index - 1]
        if "g_bExtPrecacheProcessed" in condition:
            begin, end = block_after(body, index)
            return condition, match.start(), begin, end
    raise AssertionError("no if tests g_bExtPrecacheProcessed -- the once-per-map gate is gone")


def check_gate_requires_ss_loading(source: str) -> None:
    body = function_body(source)
    condition, _, _, _ = gate_condition(body)
    terms = [unwrap(term) for term in split_top_level(unwrap(condition), "&&")]
    assert "!g_bExtPrecacheProcessed" in terms, (
        f"the gate is not a conjunction with !g_bExtPrecacheProcessed: if ({condition})"
    )
    state_terms = [term for term in terms if re.search(STATE_TEST, term)]
    assert state_terms, (
        "the gate no longer requires GetState() == ss_loading at top level. Without it, "
        "a precache during changelevel teardown runs plugin_precache and "
        f"ENGINE_FORCE_UNMODIFIED while ss_active: if ({condition})"
    )
    for term in state_terms:
        alternatives = [unwrap(alt) for alt in split_top_level(term, "||")]
        allowed = [alt for alt in alternatives if alt not in ("!RehldsData",)]
        assert len(allowed) == 1 and re.fullmatch(STATE_TEST, allowed[0]), (
            "the ss_loading test is OR'd with something other than the no-ReHLDS-data "
            f"fallback, so it no longer gates: ({term})"
        )


def check_once_per_map_work_is_inside_the_gate(source: str) -> None:
    body = function_body(source)
    _, if_start, begin, end = gate_condition(body)
    gated = body[begin:end]
    outside = body[:if_start] + body[end:]

    assert "g_bExtPrecacheProcessed = true;" in gated, (
        "g_bExtPrecacheProcessed is no longer set inside the ss_loading gate"
    )
    assert "g_bExtPrecacheProcessed = true;" not in outside, (
        "g_bExtPrecacheProcessed is set outside the gate, so a teardown precache disarms "
        "the hook and the real load never runs plugin_precache"
    )
    for token in ("ENGINE_FORCE_UNMODIFIED", "FF_PluginPrecache"):
        assert token in gated, f"{token} not found inside the gate -- dead probe"
        assert token not in outside, (
            f"{token} is reachable outside the ss_loading gate, where the engine Host_Errors"
        )


def test_gate_requires_ss_loading() -> None:
    check_gate_requires_ss_loading(META_API)


def test_once_per_map_work_is_inside_the_gate() -> None:
    check_once_per_map_work_is_inside_the_gate(META_API)


def selftest() -> int:
    gate = "if (!g_bExtPrecacheProcessed && (!RehldsData || RehldsData->GetState() == ss_loading))"
    assert META_API.count(gate) == 1, "selftest anchor not found -- update the mutations"
    body = function_body(META_API)
    cases = [
        ("the state condition removed (the pre-#198 shape)",
         check_gate_requires_ss_loading,
         META_API.replace(gate, "if (!g_bExtPrecacheProcessed)", 1)),
        ("the state test inverted",
         check_gate_requires_ss_loading,
         META_API.replace(gate, gate.replace("== ss_loading", "!= ss_loading"), 1)),
        ("the state test OR'd with the armed flag",
         check_gate_requires_ss_loading,
         META_API.replace(gate, gate.replace("&& (", "|| ("), 1)),
        ("the state test widened with another alternative",
         check_gate_requires_ss_loading,
         META_API.replace(gate, gate.replace("== ss_loading)", "== ss_loading || true)"), 1)),
        ("the armed flag set before the gate",
         check_once_per_map_work_is_inside_the_gate,
         META_API.replace(gate, "g_bExtPrecacheProcessed = true;\n\t" + gate, 1)),
        ("force_unmodified processed after the gate",
         check_once_per_map_work_is_inside_the_gate,
         META_API.replace(SIGNATURE + body,
                          SIGNATURE + body.replace("\treturn chain->callNext(s);\n",
                                                   "\tENGINE_FORCE_UNMODIFIED(0, 0, 0, s);\n"
                                                   "\treturn chain->callNext(s);\n"), 1)),
        ("plugin_precache fired before the gate",
         check_once_per_map_work_is_inside_the_gate,
         META_API.replace(gate, "executeForwards(FF_PluginPrecache);\n\t" + gate, 1)),
    ]

    failures = []
    for label, check, mutated in cases:
        if mutated == META_API:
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
    print(f"PASS {len(tests)} precache gate contract tests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
