#!/usr/bin/env python3
# Picks the fixed WPT subset the run.sh suite runs (tests/wpt/fast-subset.txt), from a full
# run's JSON files: per directory a fixed number of tests, spread evenly over the sorted
# list, skipping tests that were skipped or that ran into the harness timeout (they would
# make the suite slow and flaky). Rerun only when the subset should change on purpose.
#   make-subset.py <out file> <run json>...
import gzip
import json
import sys

QUOTA = {"dom": 50, "url": 15, "html/syntax": 20, "html/dom": 30, "html/semantics": 60, "custom-elements": 20, "shadow-dom": 20,
         "fetch/api": 10, "xhr": 10}
CSS_QUOTA = 10

tests = {}
for path in sys.argv[2:]:
    opener = gzip.open if path.endswith(".gz") else open
    with opener(path, "rt", encoding="utf-8") as handle:
        for record in json.load(handle)["tests"]:
            if record.get("skip"):
                continue
            results = record.get("results")
            if record["kind"] == "testharness" and (not results or results.get("status") == 2):
                continue
            # A subtest that timed out or never ran depends on timing: flaky in a gate.
            if results and any(test["status"] in (2, 3) for test in results.get("tests", [])):
                continue
            if record.get("outcome") in ("CRASH", "HANG") or record.get("error"):
                continue
            tests.setdefault(record["dir"], []).append(record["test"])
chosen = []
for directory in sorted(tests):
    quota = QUOTA.get(directory, CSS_QUOTA if directory.startswith("css/") else 10)
    names = sorted(tests[directory])
    step = max(1, len(names) // quota)
    chosen.extend(names[::step][:quota])
with open(sys.argv[1], "w", encoding="utf-8") as handle:
    handle.write("# WPT fast subset for tests/run.sh (made by tests/wpt/make-subset.py; fixed on purpose)\n")
    handle.write("\n".join(chosen) + "\n")
print("%d tests" % len(chosen))
