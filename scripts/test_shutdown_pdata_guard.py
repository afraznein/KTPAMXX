#!/usr/bin/env python3
"""Source-contract test for the console-quit teardown window.

`quit` runs Host_ShutdownServer from Cbuf_Execute, which frees every entity's
private data, and the same host frame then still calls SV_Frame. Two guards keep
plugin code from reading freed game data in that window:

- SV_Frame_RH returns before tasks, frame callbacks and putinserver forwards
  when the server is no longer active (Metamod never reaches StartFrame then).
- The dodx CP and capture-area natives check the entity's private data before
  every GET_CA_PD / GET_CP_PD read, and return 0 instead of dereferencing NULL.

Neither window is reachable from Tier-2 on demand, so this reads the source.

    python3 scripts/test_shutdown_pdata_guard.py            # check this tree
    python3 scripts/test_shutdown_pdata_guard.py --selftest # prove the checks can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]


def read(*parts: str) -> str:
    return (ROOT.joinpath(*parts)).read_text(encoding="utf-8").replace("\r", "")


META_API = read("amxmodx", "meta_api.cpp")
NCP = read("modules", "dod", "dodx", "NCP.cpp")
DODX_H = read("modules", "dod", "dodx", "dodx.h")


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def function_body(source: str, signature: str) -> str:
    match = re.search(re.escape(signature) + r"\s*\{", source)
    assert match, f"{signature} definition not found -- dead probe"
    brace = match.end() - 1
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return strip_comments(source[brace + 1 : index])
    raise AssertionError(f"{signature} has no closing brace -- dead probe")


def check_frame_skips_inactive_server(meta_api: str) -> None:
    body = function_body(meta_api, "void SV_Frame_RH(IRehldsHook_SV_Frame *chain)")
    gate = re.search(r"if\s*\(\s*RehldsData\s*&&\s*!\s*RehldsData->IsActive\(\)\s*\)\s*return\s*;", body)
    assert gate, "SV_Frame_RH no longer returns on an inactive server"
    for work in ("g_tasksMngr.startFrame()", "ExecuteFrameCallbacks()", "Module_ExecuteFrameCallbacks()",
                 "FF_ClientPutInServer"):
        at = body.find(work)
        assert at >= 0, f"{work} not found in SV_Frame_RH -- dead probe"
        assert gate.start() < at, f"SV_Frame_RH runs {work} before the inactive-server return"
    assert body.find("chain->callNext()") < gate.start(), "the inactive check runs before chain->callNext()"


def check_helper_tests_pdata(dodx_h: str) -> None:
    body = function_body(dodx_h, "inline bool PDATA_USABLE(const edict_t *pEdict)")
    for term in ("pEdict", "!pEdict->free", "pEdict->pvPrivateData"):
        assert term in body, f"PDATA_USABLE no longer tests {term}"


def check_area_natives_guard_before_read(ncp: str) -> None:
    for native in ("dodx_area_get_data", "dodx_area_set_data"):
        body = function_body(ncp, f"static cell AMX_NATIVE_CALL {native}(AMX *amx, cell *params)")
        guard = body.find("PDATA_USABLE(mObjects.obj[index].pAreaEdict)")
        first_read = body.find("GET_CA_PD(")
        assert guard >= 0, f"{native} does not check the area's private data"
        assert 0 <= first_read and guard < first_read, f"{native} reads GET_CA_PD before its guard"
        assert re.search(r"if\s*\(\s*!PDATA_USABLE\(mObjects\.obj\[index\]\.pAreaEdict\)\s*\)\s*\{[^}]*return 0;",
                         body), f"{native}'s guard does not return 0"
        assert "MF_LogError" not in body[guard : body.find("}", guard)], (
            f"{native}'s dead-pdata path raises a native error, which aborts the calling public"
        )


def check_cp_reads_guarded(ncp: str) -> None:
    body = function_body(ncp, "static cell AMX_NATIVE_CALL dodx_objective_get_data(AMX *amx, cell *params)")
    cases = re.split(r"\n\s*case ", body)
    for case in cases:
        if "GET_CP_PD(" in case:
            assert "PDATA_USABLE(" in case, f"dodx_objective_get_data reads GET_CP_PD unguarded: case {case[:40]!r}"
    set_body = function_body(ncp, "static cell AMX_NATIVE_CALL dodx_objective_set_data(AMX *amx, cell *params)")
    guard = set_body.find("PDATA_USABLE(pent)")
    assert 0 <= guard < set_body.find("GET_CP_PD("), "dodx_objective_set_data reads GET_CP_PD before its guard"


def test_frame_skips_inactive_server() -> None:
    check_frame_skips_inactive_server(META_API)


def test_helper_tests_pdata() -> None:
    check_helper_tests_pdata(DODX_H)


def test_area_natives_guard_before_read() -> None:
    check_area_natives_guard_before_read(NCP)


def test_cp_reads_guarded() -> None:
    check_cp_reads_guarded(NCP)


def selftest() -> int:
    frame_gate = "\tif (RehldsData && !RehldsData->IsActive())\n\t\treturn;\n"
    area_guard = "\tif (!PDATA_USABLE(mObjects.obj[index].pAreaEdict))\n"
    cp_guard = "if (!PDATA_USABLE(mObjects.obj[index].pEdict) || FNullEnt(mObjects.obj[index].pEdict))"
    assert META_API.count(frame_gate) == 1, "selftest anchor not found: frame gate"
    assert NCP.count(area_guard) == 2, "selftest anchor not found: area guards"
    assert NCP.count(cp_guard) >= 1, "selftest anchor not found: CP guard"

    cases = [
        ("the inactive-server return removed", check_frame_skips_inactive_server,
         META_API.replace(frame_gate, "", 1)),
        ("the inactive-server return moved after the tasks", check_frame_skips_inactive_server,
         META_API.replace(frame_gate, "", 1).replace(
             "\t\tCoreCfg.OnMapConfigTimer();\n\t}\n", "\t\tCoreCfg.OnMapConfigTimer();\n\t}\n" + frame_gate, 1)),
        ("PDATA_USABLE no longer checks pvPrivateData", check_helper_tests_pdata,
         DODX_H.replace("&& pEdict->pvPrivateData", "", 1)),
        ("dodx_area_get_data guard removed", check_area_natives_guard_before_read,
         NCP.replace(area_guard, "\tif (false)\n", 1)),
        ("dodx_area_set_data guard removed", check_area_natives_guard_before_read,
         NCP[: NCP.rfind(area_guard)] + "\tif (false)\n" + NCP[NCP.rfind(area_guard) + len(area_guard):]),
        ("a CP pdata read back to a bare NULL check", check_cp_reads_guarded,
         NCP.replace(cp_guard, "if (!mObjects.obj[index].pEdict || FNullEnt(mObjects.obj[index].pEdict))", 1)),
        ("dodx_objective_set_data guard removed", check_cp_reads_guarded,
         NCP.replace("\tif (!PDATA_USABLE(pent))\n", "\tif (false)\n", 1)),
    ]

    BASE = {
        check_frame_skips_inactive_server: META_API,
        check_helper_tests_pdata: DODX_H,
        check_area_natives_guard_before_read: NCP,
        check_cp_reads_guarded: NCP,
    }
    failures = []
    for label, check, mutated in cases:
        try:
            check(BASE[check])
        except AssertionError as error:
            failures.append(f"the unmutated tree fails the check behind '{label}': {error}")
            continue
        if mutated == BASE[check]:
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
    print(f"PASS {len(tests)} shutdown pdata guard contract tests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
