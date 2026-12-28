#!/usr/bin/env python3
"""Source-contract tests: core checks a command's admin flag before running it.

scripts/test_cmd_access.cpp covers the decision, but it mirrors the dispatch loop, so
it cannot notice the real loop losing the call. These assert the shape of
SV_ClientCommand_RH, that the reference it copies (cmd_access) has not moved, and that
the server console and rcon path stays unchecked. Run:

    python3 scripts/test_cmd_access_order.py            # check this tree
    python3 scripts/test_cmd_access_order.py --selftest # prove the gate can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
META = (ROOT / "amxmodx" / "meta_api.cpp").read_text(encoding="utf-8")
SRVCMD = (ROOT / "amxmodx" / "srvcmd.cpp").read_text(encoding="utf-8")
HEADER = (ROOT / "amxmodx" / "KTPCmdAccess.h").read_text(encoding="utf-8")
CONST = (ROOT / "plugins" / "include" / "amxconst.inc").read_text(encoding="utf-8")

CLIENT = "static void SV_ClientCommand_RH(IRehldsHook_SV_ClientCommand *chain, edict_t *pEdict)"
ALLOWED = "static bool KTP_CommandAllowed(const CPlayer *pPlayer, CmdMngr::Command &command)"
CONSOLE = "void plugin_srvcmd()"
GUARD = "if (!KTP_CommandAllowed(pPlayer, *aa))"
RUN = "executeForwards((*aa).getFunction()"


def body(source: str, signature: str) -> str:
    """The definition's body, without // comments."""
    match = re.search(re.escape(signature) + r"\s*\{", source)
    assert match, f"missing definition: {signature} -- dead probe"
    depth = 0
    for index in range(match.end() - 1, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return re.sub(r"//[^\n]*", "", source[match.end() : index])
    raise AssertionError("missing closing brace -- dead probe")


def check_guard_precedes_the_handler(meta: str) -> None:
    text = body(meta, CLIENT)
    run = text.find(RUN)
    assert run >= 0, "the handler call is gone -- dead probe"
    assert text.count(RUN) == 1, "a second handler call site appeared; it needs the check too"
    guard = text.find(GUARD)
    assert 0 <= guard < run, "a client's command reaches the plugin handler without core's access check"
    branch = text[guard:run]
    assert re.search(r"refused = true;\s*\+\+aa;\s*continue;\s*\}", branch), (
        "the refusal no longer skips to the next registration"
    )
    assert "KTP_LogRefusedCommand(pPlayer, pEdict, *aa);" in branch, "a refused command is no longer logged"


def check_refusal_is_kept_from_the_game(meta: str) -> None:
    assert re.search(r"if \(refused\)\s*\{.*?supercede = true;\s*\}\s*if \(!strcmp\(cmd, \"menuselect\"\)\)",
                     body(meta, CLIENT), re.S), "a refused chat command would come out as chat"


def check_decision_inputs(meta: str) -> None:
    text = body(meta, ALLOWED)
    assert "KTPCommandAllowed(command.getFlags(), pPlayer->flags[0], isServerHost)" in text, (
        "the check no longer compares the registered flags with the player's"
    )
    assert "|| KTPIsChatListener(command.getCommand(), command.getArgument())" in text, (
        "a flagged bare say hook would swallow ordinary players' chat"
    )


def check_console_is_unchecked(srvcmd: str) -> None:
    text = body(srvcmd, CONSOLE)
    assert "executeForwards(" in text, "console dispatch not recognised -- dead probe"
    assert "CommandAllowed" not in text, "the server console and rcon must not be checked"


def check_constants_match(header: str, const: str) -> None:
    for name in ("ADMIN_ADMIN", "ADMIN_USER"):
        ours = re.search(rf"KTP_{name} = 1 << (\d+);", header)
        theirs = re.search(rf"#define {name}\s+\(1<<(\d+)\)", const)
        assert ours and theirs, f"{name} not found -- dead probe"
        assert ours.group(1) == theirs.group(1), f"{name} differs between core and amxconst.inc"


def run_checks(meta: str, srvcmd: str, header: str, const: str) -> int:
    check_guard_precedes_the_handler(meta)
    check_refusal_is_kept_from_the_game(meta)
    check_decision_inputs(meta)
    check_console_is_unchecked(srvcmd)
    check_constants_match(header, const)
    return 5


def mutations():
    def meta(old, new):
        assert META.count(old) == 1, f"stale anchor: {old!r}"
        return META.replace(old, new), SRVCMD, HEADER, CONST

    yield "check removed", meta(GUARD, "if (false)")
    yield "check commented out", meta(GUARD, "// " + GUARD)
    yield "refusal falls through", meta("refused = true;\n\t\t\t\t++aa;\n\t\t\t\tcontinue;", "refused = true;")
    yield "refusal not logged", meta("KTP_LogRefusedCommand(pPlayer, pEdict, *aa);", "")
    yield "refusal reaches the game", meta("\t\t}\n\t\tsupercede = true;\n\t}\n\n\t// Check menu", "\t\t}\n\t}\n\n\t// Check menu")
    yield "wrong flag set", meta("pPlayer->flags[0], isServerHost", "-1, isServerHost")
    yield "chat listener not exempt", meta("\n\t\t|| KTPIsChatListener(command.getCommand(), command.getArgument())", "")
    yield "console checked", (META, SRVCMD.replace(
        "\t\t\tcell ret = executeForwards(", "\t\t\tif (!KTP_CommandAllowed(0, *a)) break;\n\t\t\tcell ret = executeForwards(", 1), HEADER, CONST)
    yield "constant drift", (META, SRVCMD, HEADER.replace("1 << 24", "1 << 23", 1), CONST)


def selftest() -> int:
    rejected = 0
    for name, sources in mutations():
        assert sources != (META, SRVCMD, HEADER, CONST), f"mutation {name!r} changed nothing -- stale anchor"
        try:
            run_checks(*sources)
        except AssertionError as error:
            assert "dead probe" not in str(error), f"mutation {name!r} hit a dead probe: {error}"
            print(f"rejected as required: {name}")
            rejected += 1
            continue
        raise AssertionError(f"mutation {name!r} passed every check")
    return rejected


def main() -> int:
    count = run_checks(META, SRVCMD, HEADER, CONST)
    if "--selftest" in sys.argv[1:]:
        print(f"selftest: {selftest()} mutations rejected")
    else:
        print(f"command access: {count} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
