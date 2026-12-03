#!/usr/bin/env python3
"""Source-contract test for where extension mode clears plugin-owned map state.

On a map change the engine runs SV_InactivateClients, then the next map's
precache (PF_precache_model_I_RH fires plugin_precache), then SV_ActivateServer
(KTPAMX_ReloadPlugins fires plugin_init). Tasks, data handles, menus, cvar hooks
and module hookchains created in plugin_precache must survive to plugin_init, so
they are cleared in SV_InactivateClients_RH, after plugin_end, and never in the
activation path. Under Metamod the same clears run in C_ServerDeactivate_Post,
which is also before the next precache.

The Tier-2 suite does not change maps between precache and init on a
second map, so this reads the source and asserts the order. Run:

    python3 scripts/test_map_state_clear_order.py            # check this tree
    python3 scripts/test_map_state_clear_order.py --selftest # prove the checks can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
META_API = (ROOT / "amxmodx" / "meta_api.cpp").read_text(encoding="utf-8").replace("\r", "")

CLEAR_FN = "KTPAMX_ClearPluginMapState"
CLEARS = (
    "g_tasksMngr.clear()",
    "g_frameActionMngr.clear()",
    "ClearMenus()",
    "modules_callPluginsUnloading()",
    "ArrayHandles.clear()",
    "TrieHandles.clear()",
    "TrieIterHandles.clear()",
    "TrieSnapshotHandles.clear()",
    "DataPackHandles.clear()",
    "TextParsersHandles.clear()",
    "GameConfigHandle.clear()",
    "g_hudsync.clear()",
    "DynamicAdmins.clear()",
    "g_CvarManager.OnPluginUnloaded()",
    "g_xvars.clear()",
)


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def function_body(source: str, name: str) -> str:
    """Body of the extension-mode definition of name (not a prototype or call)."""
    match = re.search(r"\nstatic\s+\w+\s+" + re.escape(name) + r"\s*\([^;{]*\)\s*\{", source)
    assert match, f"{name} definition not found -- dead probe"
    depth = 0
    for index in range(match.end() - 1, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return strip_comments(source[match.end() : index])
    raise AssertionError(f"{name} has no closing brace -- dead probe")


def calls(body: str, token: str) -> bool:
    return re.search(r"(?<![\w.>])" + re.escape(token.rstrip("()")) + r"\s*\(", body) is not None


def check_clear_function_holds_every_clear(source: str) -> None:
    body = function_body(source, CLEAR_FN)
    missing = [token for token in CLEARS if not calls(body, token)]
    assert not missing, f"{CLEAR_FN} no longer clears: {', '.join(missing)}"


def check_activation_path_does_not_clear(source: str) -> None:
    for name in ("KTPAMX_ReloadPlugins", "SV_ActivateServer_RH", "PF_precache_model_I_RH"):
        body = function_body(source, name)
        found = [token for token in CLEARS + (CLEAR_FN + "()",) if calls(body, token)]
        assert not found, (
            f"{name} clears {', '.join(found)}; it runs after the next map's plugin_precache, "
            "so this destroys what precache created before plugin_init sees it"
        )


def check_inactivate_clears_after_plugin_end_and_callnext(source: str) -> None:
    body = function_body(source, "SV_InactivateClients_RH")
    plugin_end = body.find("executeForwards(FF_PluginEnd)")
    call_next = body.rfind("chain->callNext()")
    clear = re.search(r"if\s*\(\s*deactivated\s*\)\s*" + re.escape(CLEAR_FN) + r"\s*\(\s*\)\s*;", body)
    assert plugin_end >= 0 and call_next >= 0, "plugin_end or callNext not found -- dead probe"
    assert clear, (
        f"{CLEAR_FN}() is not called under 'if (deactivated)' in SV_InactivateClients_RH; "
        "ungated it would run on the first map's 'map' command before plugins exist"
    )
    assert len(re.findall(re.escape(CLEAR_FN) + r"\s*\(", body)) == 1, (
        f"{CLEAR_FN}() is called more than once in SV_InactivateClients_RH"
    )
    assert clear.start() > plugin_end, f"{CLEAR_FN}() runs before plugin_end"
    assert clear.start() > call_next, (
        f"{CLEAR_FN}() runs before chain->callNext(); plugin hooks on the fakeclient "
        "drops inside it would see cleared state"
    )
    gate = re.search(r"const\s+bool\s+deactivated\s*=\s*([^;]+);", body)
    assert gate, "deactivated is not a const bool in SV_InactivateClients_RH -- dead probe"
    terms = sorted(term.strip() for term in gate.group(1).split("&&"))
    assert terms == ["g_activated", "g_bRehldsExtensionInit"], (
        f"deactivated is no longer exactly g_bRehldsExtensionInit && g_activated: {gate.group(1)}"
    )


def test_clear_function_holds_every_clear() -> None:
    check_clear_function_holds_every_clear(META_API)


def test_activation_path_does_not_clear() -> None:
    check_activation_path_does_not_clear(META_API)


def test_inactivate_clears_after_plugin_end_and_callnext() -> None:
    check_inactivate_clears_after_plugin_end_and_callnext(META_API)


def without_in_clear_fn(line: str) -> str:
    start = META_API.find("static void " + CLEAR_FN + "()")
    end = META_API.find("\n}\n", start)
    assert start >= 0 and end > start, "selftest anchor not found: clear helper"
    return META_API[:start] + META_API[start:end].replace(line, "", 1) + META_API[end:]


def selftest() -> int:
    reload_anchor = "\t// Re-initialize task manager timers for new map\n"
    gated_call = "\tif (deactivated)\n\t\tKTPAMX_ClearPluginMapState();\n"
    call_next = "\t// Continue with client inactivation\n\tchain->callNext();\n"
    activate_anchor = "\t\tKTPAMX_ReloadPlugins();\n"
    for anchor in (reload_anchor, gated_call, call_next, activate_anchor):
        assert META_API.count(anchor) == 1, f"selftest anchor not found: {anchor!r}"

    cases = [
        ("tasks cleared in KTPAMX_ReloadPlugins again (the old order)",
         check_activation_path_does_not_clear,
         META_API.replace(reload_anchor, "\tg_tasksMngr.clear();\n" + reload_anchor, 1)),
        ("module hookchains dropped in KTPAMX_ReloadPlugins again",
         check_activation_path_does_not_clear,
         META_API.replace(reload_anchor, "\tmodules_callPluginsUnloading();\n" + reload_anchor, 1)),
        ("the clear helper called from SV_ActivateServer_RH",
         check_activation_path_does_not_clear,
         META_API.replace(activate_anchor, "\t\tKTPAMX_ClearPluginMapState();\n" + activate_anchor, 1)),
        ("Trie handles no longer cleared",
         check_clear_function_holds_every_clear,
         without_in_clear_fn("\tTrieHandles.clear();\n")),
        ("cvar hooks no longer cleared",
         check_clear_function_holds_every_clear,
         META_API.replace("\tg_CvarManager.OnPluginUnloaded();\n\tg_xvars.clear();\n}",
                          "\tg_xvars.clear();\n}", 1)),
        ("the clear moved before chain->callNext()",
         check_inactivate_clears_after_plugin_end_and_callnext,
         META_API.replace(gated_call, "", 1).replace(call_next, gated_call + call_next, 1)),
        ("the clear ungated",
         check_inactivate_clears_after_plugin_end_and_callnext,
         META_API.replace(gated_call, "\tKTPAMX_ClearPluginMapState();\n", 1)),
        ("the gate widened past g_activated",
         check_inactivate_clears_after_plugin_end_and_callnext,
         META_API.replace("const bool deactivated = g_bRehldsExtensionInit && g_activated;",
                          "const bool deactivated = g_bRehldsExtensionInit;", 1)),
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
    print(f"PASS {len(tests)} map-state clear order contract tests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
