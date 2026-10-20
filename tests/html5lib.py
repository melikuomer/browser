#!/usr/bin/env python3
# html5lib-tests conformance suites (milestone 9). The corpus is vendor/html5lib-tests
# (VENDORED.txt says which commit); the parser runs in tests/html5lib_tool.c, built by
# tests/run.sh. This side reads the JSON and .dat files, feeds every case through the tool
# in one process per file, and compares.
#
#   html5lib.py tokenizer <tool> <corpus dir> <known-failures file> [--update] [--report out.md]
#   html5lib.py tree      <tool> <corpus dir> <known-failures file> [--update] [--report out.md]
#
# A case that fails and is listed in the known-failures file is a known failure; one that
# fails and is not listed is a regression and fails the suite. A listed case that passes
# is reported as newly passing (take it off the list with --update, which rewrites the
# list to exactly the current failures). Parse errors are not compared: the tokenizer does
# not track them. Skipped, and counted as skipped: tokenizer cases that start in the CDATA
# section state (no CDATA outside foreign content here) and the xmlViolation file (its
# expectations are for an XML-compatible mode); tree cases marked #script-off (pages run
# with scripting on).
import json
import os
import subprocess
import sys

STATES = {
    "Data state": "Data",
    "PLAINTEXT state": "PLAINTEXT",
    "RCDATA state": "RCDATA",
    "RAWTEXT state": "RAWTEXT",
    "Script data state": "ScriptData",
}


def double_unescape(value):
    # doubleEscaped tests write their strings with \uXXXX escapes a second time, so lone
    # surrogates survive JSON; undo that layer.
    if isinstance(value, str):
        return value.encode("utf-8", "surrogatepass").decode("unicode_escape")
    if isinstance(value, list):
        return [double_unescape(item) for item in value]
    if isinstance(value, dict):
        return {double_unescape(key): double_unescape(item) for key, item in value.items()}
    return value


def normalize_tokens(tokens):
    merged = []
    for token in tokens:
        token = list(token)
        if token[0] == "Character" and merged and merged[-1][0] == "Character":
            merged[-1][1] += token[1]
            continue
        if token[0] == "StartTag":
            # [StartTag, name, attributes, self-closing] with the flag always present.
            token = ["StartTag", token[1], token[2], len(token) > 3 and bool(token[3])]
        merged.append(token)
    return merged


def decode_output(raw):
    try:
        return raw.decode("utf-8", "surrogatepass")
    except UnicodeDecodeError:
        return raw.decode("utf-8", "replace")


def run_tool(tool, mode, cases):
    payload = bytearray()
    for header, data in cases:
        payload += ("CASE %s %d\n" % (header, len(data))).encode("ascii")
        payload += data + b"\n"
    result = subprocess.run([tool, mode], input=bytes(payload), stdout=subprocess.PIPE, timeout=600)
    if result.returncode != 0:
        raise RuntimeError("%s %s exited %d" % (tool, mode, result.returncode))
    return result.stdout


def tokenizer_cases(corpus):
    directory = os.path.join(corpus, "tokenizer")
    for name in sorted(os.listdir(directory)):
        if not name.endswith(".test"):
            continue
        with open(os.path.join(directory, name), encoding="utf-8") as handle:
            content = json.load(handle)
        tests = content.get("tests", [])
        skipped = [(name + ":xml:%d" % index, "xmlViolation expectations") for index in range(len(content.get("xmlViolationTests", [])))]
        yield name, tests, skipped


def run_tokenizer(tool, corpus):
    results = {}  # file -> list of (id, outcome, detail)
    for name, tests, skipped in tokenizer_cases(corpus):
        rows = [(case_id, "skip", why) for case_id, why in skipped]
        cases = []
        expectations = []
        for index, test in enumerate(tests):
            if test.get("doubleEscaped"):
                test = dict(test, input=double_unescape(test["input"]), output=double_unescape(test["output"]))
            for state in test.get("initialStates", ["Data state"]):
                case_id = "%s:%d:%s" % (name, index, STATES.get(state, state).replace(" ", "_"))
                if state not in STATES:
                    rows.append((case_id, "skip", state))
                    continue
                last = test.get("lastStartTag") or "-"
                cases.append(("%s %s" % (STATES[state], last), test["input"].encode("utf-8", "surrogatepass")))
                expectations.append((case_id, test))
        output = run_tool(tool, "tokenize", cases).split(b"\n") if cases else []
        for position, (case_id, test) in enumerate(expectations):
            line = decode_output(output[position]) if position < len(output) else "[]"
            try:
                actual = normalize_tokens(json.loads(line))
            except ValueError:
                actual = ["unparsable output", line]
            expected = normalize_tokens(test["output"])
            if actual == expected:
                rows.append((case_id, "pass", ""))
            else:
                rows.append((case_id, "fail", "%s | input %r | want %s | got %s" % (test.get("description", ""), test["input"][:80],
                                                                               json.dumps(expected, ensure_ascii=True)[:300],
                                                                               json.dumps(actual, ensure_ascii=True)[:300])))
        results[name] = rows
    return results


def parse_dat(path):
    with open(path, "rb") as handle:
        lines = handle.read().decode("utf-8", "surrogatepass").split("\n")
    tests = []
    current = None
    section = None
    for line in lines:
        if line == "#data":
            if current is not None:
                tests.append(current)
            current = {"data": [], "document": [], "fragment": None, "script": None}
            section = "data"
            continue
        if current is None:
            continue
        if line.startswith("#") and line[1:] in ("errors", "new-errors", "document", "document-fragment", "script-off", "script-on"):
            section = line[1:]
            if section in ("script-off", "script-on"):
                current["script"] = section
            continue
        if section == "data":
            current["data"].append(line)
        elif section == "document":
            current["document"].append(line)
        elif section == "document-fragment":
            current["fragment"] = line.strip()
    if current is not None:
        tests.append(current)
    for test in tests:
        # A blank line ends each test's #document (and the file ends with one too).
        while test["document"] and test["document"][-1] == "":
            test["document"].pop()
    return tests


def run_tree(tool, corpus):
    results = {}
    directory = os.path.join(corpus, "tree-construction")
    for name in sorted(os.listdir(directory)):
        if not name.endswith(".dat"):
            continue
        tests = parse_dat(os.path.join(directory, name))
        rows = []
        cases = []
        expectations = []
        for index, test in enumerate(tests):
            case_id = "%s:%d" % (name, index)
            if test["script"] == "script-off":
                rows.append((case_id, "skip", "script-off"))
                continue
            data = "\n".join(test["data"])
            context = test["fragment"].replace(" ", "+") if test["fragment"] else "-"
            cases.append((context, data.encode("utf-8", "surrogatepass")))
            expectations.append((case_id, test, data))
        output = decode_output(run_tool(tool, "tree", cases)) if cases else ""
        dumps = output.split("#end\n")
        for position, (case_id, test, data) in enumerate(expectations):
            actual = dumps[position].rstrip("\n").split("\n") if position < len(dumps) and dumps[position] else []
            if actual == test["document"]:
                rows.append((case_id, "pass", ""))
            else:
                rows.append((case_id, "fail", "data %r%s" % (data[:100], " (fragment %s)" % test["fragment"] if test["fragment"] else "")))
        results[name] = rows
    return results


def main(arguments):
    mode, tool, corpus, known_path = arguments[:4]
    update = "--update" in arguments
    report = arguments[arguments.index("--report") + 1] if "--report" in arguments else None
    results = run_tokenizer(tool, corpus) if mode == "tokenizer" else run_tree(tool, corpus)
    known = set()
    if os.path.exists(known_path):
        with open(known_path, encoding="utf-8") as handle:
            known = {line.strip() for line in handle if line.strip() and not line.startswith("#")}
    totals = {"pass": 0, "fail": 0, "skip": 0}
    regressions = []
    newly_passing = []
    failures = []
    for name, rows in results.items():
        counts = {"pass": 0, "fail": 0, "skip": 0}
        for case_id, outcome, detail in rows:
            counts[outcome] += 1
            if outcome == "fail":
                failures.append(case_id)
                if case_id not in known:
                    regressions.append((case_id, detail))
            elif outcome == "pass" and case_id in known:
                newly_passing.append(case_id)
        for key in totals:
            totals[key] += counts[key]
        print("%-40s passed %4d failed %4d skipped %3d" % (name, counts["pass"], counts["fail"], counts["skip"]))
    for case_id, detail in regressions[:40]:
        print("REGRESSION %s %s" % (case_id, detail))
    if len(regressions) > 40:
        print("... %d more regressions" % (len(regressions) - 40))
    if newly_passing:
        print("newly passing (listed as known failures): %d, e.g. %s" % (len(newly_passing), ", ".join(newly_passing[:10])))
    if update:
        with open(known_path, "w", encoding="utf-8") as handle:
            handle.write("# html5lib %s cases that fail today (tests/html5lib.py --update writes this; keep it shrinking)\n" % mode)
            for case_id in failures:
                handle.write(case_id + "\n")
        print("known failures rewritten: %d cases in %s" % (len(failures), known_path))
        regressions = []
    if report:
        with open(report, "a", encoding="utf-8") as handle:
            ran = totals["pass"] + totals["fail"]
            handle.write("\n## %s\n\n| file | passed | failed | skipped | pass rate |\n|---|---:|---:|---:|---:|\n" % mode)
            for name, rows in results.items():
                passed = sum(1 for row in rows if row[1] == "pass")
                failed = sum(1 for row in rows if row[1] == "fail")
                skipped = sum(1 for row in rows if row[1] == "skip")
                rate = "%.1f %%" % (100.0 * passed / (passed + failed)) if passed + failed else "-"
                handle.write("| %s | %d | %d | %d | %s |\n" % (name, passed, failed, skipped, rate))
            handle.write("| **total** | %d | %d | %d | %.1f %% |\n" % (totals["pass"], totals["fail"], totals["skip"], 100.0 * totals["pass"] / ran if ran else 0))
    print("suite html5lib_%s: passed %d failed %d skipped %d (known failures %d, regressions %d, newly passing %d)"
          % (mode, totals["pass"], totals["fail"], totals["skip"], len(known), len(regressions), len(newly_passing)))
    return 1 if regressions else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
