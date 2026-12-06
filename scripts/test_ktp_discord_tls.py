#!/usr/bin/env python3
"""Source-contract test for ktp_discord.inc's curl senders.

Every plugin that includes the file sends X-Relay-Auth through these senders, so:
  - no sender may switch certificate checking off, and each applies
    ktp_discord_curl_tls before it starts the transfer;
  - every transfer starts through ktp_discord_curl_start, which frees the handle
    when curl_easy_perform reports it did not start (the completion callback then
    never fires, so nothing else would);
  - the prewarm re-opens its once-per-process latch when the start fails.

There is no Pawn runtime in CI, so this reads the source. Run:

    python3 scripts/test_ktp_discord_tls.py            # check this tree
    python3 scripts/test_ktp_discord_tls.py --selftest # prove the checks can fail
"""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
INC = (ROOT / "plugins" / "include" / "ktp_discord.inc").read_text(encoding="utf-8").replace("\r", "")

SENDERS = ("ktp_discord_prewarm", "ktp_discord_curl_post")


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def function_body(source: str, name: str) -> str:
    match = re.search(r"^stock\s+(?:\w+:)?" + re.escape(name) + r"\s*\([^)]*\)\s*\{", source, re.M)
    assert match, f"{name} definition not found -- dead probe"
    depth = 0
    for index in range(match.end() - 1, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[match.end():index]
    raise AssertionError(f"{name}: missing closing brace -- dead probe")


def check_no_sender_disables_verification(source: str) -> None:
    code = strip_comments(source)
    off = re.findall(r"CURLOPT_SSL_VERIFY(?:PEER|HOST)\s*,\s*0\s*\)", code)
    assert not off, f"certificate checking switched off: {off}"
    tls = function_body(code, "ktp_discord_curl_tls")
    assert re.search(r"CURLOPT_SSL_VERIFYPEER\s*,\s*1\s*\)", tls), "ktp_discord_curl_tls does not set VERIFYPEER 1"
    assert re.search(r"CURLOPT_SSL_VERIFYHOST\s*,\s*2\s*\)", tls), "ktp_discord_curl_tls does not set VERIFYHOST 2"
    for name in SENDERS:
        body = function_body(code, name)
        at_tls = body.find("ktp_discord_curl_tls(curl)")
        at_start = body.find("ktp_discord_curl_start(curl)")
        assert at_tls >= 0, f"{name} never applies ktp_discord_curl_tls"
        assert at_start > at_tls, f"{name} starts the transfer before applying TLS settings"


def check_every_start_frees_a_refused_handle(source: str) -> None:
    code = strip_comments(source)
    performs = re.findall(r"curl_easy_perform\s*\(", code)
    assert len(performs) == 1, f"{len(performs)} curl_easy_perform calls; every start must go through ktp_discord_curl_start"
    start = function_body(code, "ktp_discord_curl_start")
    match = re.search(r"new\s+(\w+)\s*=\s*curl_easy_perform\s*\(", start)
    assert match, "ktp_discord_curl_start does not keep curl_easy_perform's return"
    ret = match.group(1)
    branch = re.search(r"if\s*\(\s*" + re.escape(ret) + r"\s*!=\s*0\s*\)\s*\{(.*?)\}", start, re.S)
    assert branch, "ktp_discord_curl_start does not test the return against 0"
    assert "curl_easy_cleanup(curl)" in branch.group(1), "a refused start does not free the handle"
    assert re.search(r"return\s+false", branch.group(1)), "a refused start does not report failure"


def check_prewarm_reopens_its_latch(source: str) -> None:
    body = function_body(strip_comments(source), "ktp_discord_prewarm")
    assert re.search(r"if\s*\(\s*!\s*ktp_discord_curl_start\s*\(\s*curl\s*\)\s*\)\s*g_ktpDiscordPrewarmed\s*=\s*false",
                     body), "prewarm leaves its latch set when the start fails"


CHECKS = (
    check_no_sender_disables_verification,
    check_every_start_frees_a_refused_handle,
    check_prewarm_reopens_its_latch,
)


def selftest() -> int:
    cases = [
        ("VERIFYPEER 0 back in a sender",
         check_no_sender_disables_verification,
         INC.replace("    ktp_discord_curl_tls(curl);\n", "    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0);\n", 1)),
        ("VERIFYHOST 0 in the TLS helper",
         check_no_sender_disables_verification,
         INC.replace("CURLOPT_SSL_VERIFYHOST, 2)", "CURLOPT_SSL_VERIFYHOST, 0)", 1)),
        ("a bare perform in a sender",
         check_every_start_frees_a_refused_handle,
         INC.replace("    ktp_discord_curl_start(curl);\n", "    curl_easy_perform(curl, \"ktp_discord_curl_callback\");\n", 1)),
        ("a refused start that keeps the handle",
         check_every_start_frees_a_refused_handle,
         INC.replace("        curl_easy_cleanup(curl);\n        return false;", "        return false;", 1)),
        ("a prewarm that ignores the start result",
         check_prewarm_reopens_its_latch,
         INC.replace("    if (!ktp_discord_curl_start(curl))\n        g_ktpDiscordPrewarmed = false;",
                     "    ktp_discord_curl_start(curl);", 1)),
    ]

    failures = []
    for label, check, mutated in cases:
        if mutated == INC:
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
    for check in CHECKS:
        check(INC)
        print(f"PASS {check.__name__}")
    print(f"PASS {len(CHECKS)} ktp_discord.inc curl contract checks")
    return 0


if __name__ == "__main__":
    sys.exit(main())
