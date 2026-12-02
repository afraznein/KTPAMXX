#!/usr/bin/env python3
"""Check that a vendored ReHLDS interface class is an in-order prefix of the engine's.

A consumer calls a virtual by slot number, fixed at compile time, so the vendored
class must list the engine's virtuals in the same order with the same signatures.
It may stop short (slots are append-only at the engine's tail), but a reorder, an
insert or a changed signature is a silent wrong call at runtime, not a load error.

The ss_loading precache gate reads IRehldsServerData::GetState(), and
rehlds_api_prefix.py (the engine's checker) does not cover that header.

    python3 scripts/check_vtable_prefix.py --engine E.h --consumer C.h --class IRehldsServerData
    python3 scripts/check_vtable_prefix.py --selftest   # prove the check can fail
"""

import argparse
import re
import sys


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def class_body(text: str, name: str) -> str:
    match = re.search(r"\bclass\s+" + re.escape(name) + r"\b[^;{]*\{", text)
    if not match:
        raise ValueError(f"class {name} not found")
    depth = 0
    start = match.end() - 1
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[start + 1 : index]
    raise ValueError(f"class {name} has no closing brace")


def virtuals(text: str, name: str) -> list:
    body = class_body(strip_comments(text.replace("\r", "")), name)
    # A declaration runs to its ';' or to the end of an inline body ('{ }').
    found = re.findall(r"\bvirtual\b[^;{}]*(?:;|\{[^{}]*\})", body)
    slots = [" ".join(re.sub(r"\s*([(),*&{}=;])\s*", r"\1", decl).split()) for decl in found]
    if not slots:
        raise ValueError(f"class {name} declares no virtuals -- dead probe")
    return slots


def check(engine_text: str, consumer_text: str, name: str) -> list:
    """Return a list of problems; empty means the consumer is a valid prefix."""
    engine = virtuals(engine_text, name)
    consumer = virtuals(consumer_text, name)
    problems = []
    if len(consumer) > len(engine):
        problems.append(f"{name}: consumer has {len(consumer)} virtuals, engine only {len(engine)}")
    for slot, (want, have) in enumerate(zip(engine, consumer)):
        if want != have:
            problems.append(f"{name} slot {slot}: engine '{want}', consumer '{have}'")
            break
    return problems


def run(engine_path: str, consumer_path: str, names: list) -> int:
    with open(engine_path, encoding="utf-8", errors="replace") as fp:
        engine_text = fp.read()
    with open(consumer_path, encoding="utf-8", errors="replace") as fp:
        consumer_text = fp.read()
    failed = False
    for name in names:
        try:
            problems = check(engine_text, consumer_text, name)
        except ValueError as exc:
            problems = [str(exc)]
        if problems:
            failed = True
            for problem in problems:
                print(f"::error::{problem}")
        else:
            count = len(virtuals(consumer_text, name))
            print(f"OK: {name} is an in-order prefix of the engine's ({count} slots)")
    return 1 if failed else 0


ENGINE_SAMPLE = """
// engine copy
class IThing {
public:
	virtual ~IThing() { }

	virtual int GetA() = 0;   // comment
	virtual void SetA(int a) = 0;
	virtual server_state_t GetState() = 0;
	virtual struct model_s *GetModel(int index) = 0;
	virtual sizebuf_t *GetSignonBuf() = 0;
};
"""

CONSUMER_SAMPLE = """
class IThing {
public:
	virtual ~IThing() { }
	virtual int  GetA() = 0;
	virtual void SetA( int a ) = 0;
	virtual server_state_t GetState() = 0;
	virtual struct model_s* GetModel(int index) = 0;
};
"""


def selftest() -> int:
    accept = [
        ("identical class", ENGINE_SAMPLE),
        ("whitespace, comments and a shorter tail", CONSUMER_SAMPLE),
        ("CRLF line endings", CONSUMER_SAMPLE.replace("\n", "\r\n")),
    ]
    reject = [
        ("two slots swapped",
         CONSUMER_SAMPLE.replace("virtual int  GetA() = 0;\n\tvirtual void SetA( int a ) = 0;",
                                 "virtual void SetA( int a ) = 0;\n\tvirtual int  GetA() = 0;")),
        ("a slot inserted mid-class",
         CONSUMER_SAMPLE.replace("virtual server_state_t GetState() = 0;",
                                 "virtual bool IsNew() = 0;\n\tvirtual server_state_t GetState() = 0;")),
        ("a slot removed mid-class", CONSUMER_SAMPLE.replace("virtual void SetA( int a ) = 0;", "")),
        ("a changed signature", CONSUMER_SAMPLE.replace("GetModel(int index)", "GetModel(short index)")),
        ("a changed return type", CONSUMER_SAMPLE.replace("server_state_t GetState", "int GetState")),
        ("more slots than the engine",
         ENGINE_SAMPLE.replace("};", "\tvirtual void Extra() = 0;\n};")),
        ("the class missing", CONSUMER_SAMPLE.replace("class IThing", "class IOther")),
        ("a class with no virtuals", "class IThing {\npublic:\n\tint x;\n};\n"),
    ]
    failures = []
    for label, consumer in accept:
        try:
            problems = check(ENGINE_SAMPLE, consumer, "IThing")
        except ValueError as exc:
            problems = [str(exc)]
        if problems:
            failures.append(f"rejected a valid tree ({label}): {problems}")
        else:
            print(f"PASS selftest accepts: {label}")
    for label, consumer in reject:
        try:
            problems = check(ENGINE_SAMPLE, consumer, "IThing")
        except ValueError:
            problems = ["raised"]
        if problems:
            print(f"PASS selftest rejects: {label}")
        else:
            failures.append(f"accepted a tree with {label}")
    for failure in failures:
        print(f"SELFTEST FAILED: {failure}", file=sys.stderr)
    if failures:
        return 1
    print(f"PASS {len(accept) + len(reject)} selftest cases")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--engine")
    parser.add_argument("--consumer")
    parser.add_argument("--class", dest="classes", action="append", default=[])
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    if not (args.engine and args.consumer and args.classes):
        parser.error("--engine, --consumer and at least one --class are required")
    return run(args.engine, args.consumer, args.classes)


if __name__ == "__main__":
    sys.exit(main())
