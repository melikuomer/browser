#!/usr/bin/env python3
# web-platform-tests in the host harness (milestone 10). Finds the tests in the chosen
# directories of the WPT checkout, skips (and counts, by reason) what this setup cannot
# run, serves the rest with tests/wpt/server.py, runs them in tests/wpt/WptRunner.java
# (one JVM, restarted after a crash: the crashing test is recorded as CRASH), and writes
#   <out>.json  one record per test (machine-readable; later runs diff against it)
#   <out>.md    per directory: tests and subtests passed/failed/skipped, skip reasons, the
#               20 most common failure causes
#   run.py --root ~/tools/wpt --out reports/conformance/wpt-baseline dom url ...
#   run.py ... --list tests/wpt/fast-subset.txt --expect tests/wpt/fast-expected.json
#          (the run.sh suite: a fixed list, failing only on tests worse than expected)
import argparse
import collections
import gzip
import json
import os
import re
import socket
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

SUBTEST_STATUS = {0: "PASS", 1: "FAIL", 2: "TIMEOUT", 3: "NOTRUN", 4: "PRECONDITION_FAILED"}
HARNESS_STATUS = {0: "OK", 1: "ERROR", 2: "TIMEOUT", 3: "PRECONDITION_FAILED"}


def read(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def any_js_globals(source):
    for line in source.splitlines()[:30]:
        match = re.match(r"\s*//\s*META:\s*global=(.*)$", line)
        if match:
            return [part.strip() for part in match.group(1).split(",")]
    return ["window", "dedicatedworker"]


def helper_sources(wpt, path, source):
    """The test's own helper scripts (same checkout, not the harness): a test whose helper
    talks to a Python handler needs it as much as one that does so itself."""
    texts = []
    for src in re.findall(r"""<script[^>]*\ssrc=["']?([^"' >]+\.js)""", source, re.I):
        if src.startswith(("/resources/testharness", "http:", "https:", "data:")):
            continue
        local = os.path.join(wpt, src.lstrip("/")) if src.startswith("/") else os.path.join(os.path.dirname(path), src)
        if os.path.isfile(local):
            texts.append(read(local))
    return "\n".join(texts)


def skip_reason(name, source):
    if "-manual." in name:
        return "manual"
    if ".https." in name or ".h2." in name:
        return "https"
    # .xht/.xhtml (most CSS2-era reftests) go through the HTML parser: there is no XML
    # parser here, and well-formed XHTML parses the same as HTML except for self-closing
    # non-void tags. SVG and XML documents need real XML parsing: skipped.
    if name.endswith((".svg", ".xml")):
        return "xml document"
    if "/resources/testdriver.js" in source:
        return "testdriver (needs automation)"
    if re.search(r"\{\{(domains|hosts)\[", source) or re.search(r"ports\[(https|ws|wss|h2|http-[a-z]+)\]|ports\[http\]\[1\]", source):
        return "other hosts/ports"
    if re.search(r"""["'/][\w./-]*\.py(\?|["'])""", source):
        return "python handler"
    if "SharedArrayBuffer" in source or "crossOriginIsolated" in source:
        return "cross-origin isolation"
    return None


def discover(wpt, directories):
    tests = []
    for directory in directories:
        base = os.path.join(wpt, directory)
        for folder, subfolders, files in os.walk(base):
            subfolders[:] = sorted(entry for entry in subfolders if entry not in ("resources", "support", "reference", "tools", "META.yml"))
            for name in sorted(files):
                path = os.path.join(folder, name)
                relative = "/" + os.path.relpath(path, wpt)
                top = directory
                if name.endswith((".any.js", ".window.js")):
                    source = read(path)
                    globals_ = any_js_globals(source)
                    url = relative[:-3] + ".html"
                    long_timeout = "META: timeout=long" in source
                    reason = skip_reason(name, source)
                    if name.endswith(".any.js"):
                        # Dedicated worker variants (#83), named as wptserve names them; "worker"
                        # means every worker kind, dedicated among them. Shared and service
                        # workers are not variants here (none exist in this browser).
                        dedicated = "dedicatedworker" in globals_ or "worker" in globals_
                        if dedicated:
                            tests.append({"test": relative[:-3] + ".worker.html", "dir": top, "kind": "testharness", "skip": reason, "long": long_timeout})
                        if "dedicatedworker-module" in globals_:
                            tests.append({"test": relative[:-3] + ".worker-module.html", "dir": top, "kind": "testharness", "skip": reason,
                                          "long": long_timeout})
                        if "window" not in globals_:
                            if not dedicated and "dedicatedworker-module" not in globals_:
                                tests.append({"test": url, "dir": top, "kind": "testharness", "skip": "worker-only (no window variant)"})
                            continue
                    tests.append({"test": url, "dir": top, "kind": "testharness", "skip": reason, "long": long_timeout})
                    continue
                if name.endswith(".worker.js"):
                    # A test that is a worker script of its own (importScripts the harness, done()).
                    source = read(path)
                    tests.append({"test": relative[:-3] + ".html", "dir": top, "kind": "testharness", "skip": skip_reason(name, source),
                                  "long": "META: timeout=long" in source})
                    continue
                if not name.endswith((".html", ".htm", ".xhtml", ".xht", ".svg")):
                    continue
                if "-ref." in name or name.endswith("-ref.html") or "/reference/" in relative:
                    continue
                source = read(path)
                if "/resources/testharness.js" in source:
                    # XHTML testharness tests need the XML parser (CDATA in their scripts,
                    # namespaces): skipped like .svg/.xml. Their reftests still run as HTML.
                    reason = "xml document" if name.endswith((".xhtml", ".xht")) else skip_reason(name, source + "\n" + helper_sources(wpt, path, source))
                    tests.append({"test": relative, "dir": top, "kind": "testharness", "skip": reason,
                                  "long": bool(re.search(r'name=["\']?timeout["\']?\s+content=["\']?long', source))})
                    continue
                match = re.search(r"""<link[^>]*rel=["']?(match|mismatch)["']?[^>]*>""", source, re.I)
                if not match:
                    continue
                href = re.search(r"""href=["']?([^"' >]+)""", match.group(0))
                if not href:
                    continue
                reference = os.path.normpath(os.path.join(os.path.dirname(relative), href.group(1))) if not href.group(1).startswith("/") else href.group(1)
                fuzzy = re.search(r"""<meta[^>]*name=["']?fuzzy["']?[^>]*content=["']([^"']*)["']""", source, re.I)
                difference, pixels = "0-0", "0-0"
                if fuzzy:
                    content = fuzzy.group(1)
                    if ":" in content.split(";")[0] and "=" not in content.split(";")[0].split(":")[0]:
                        content = content.split(":", 1)[1]
                    values = re.findall(r"(?:maxDifference=|totalPixels=)?(\d+(?:-\d+)?)", content)
                    if len(values) >= 2:
                        difference, pixels = values[0], values[1]
                tests.append({"test": relative, "dir": top, "kind": "reftest", "match": match.group(1).lower(), "reference": reference,
                              "fuzzy": [difference, pixels], "skip": skip_reason(name, source)})
    return tests


def free_port():
    probe = socket.socket()
    probe.bind(("127.0.0.1", 0))
    port = probe.getsockname()[1]
    probe.close()
    return port


def run_tests(tests, wpt, port, timeout_ms, progress):
    # WPT_BUILD: a frozen copy of the library, classes and prelude (a long baseline run must
    # not pick up edits made while it runs); default: this tree's out/host and src/js.
    build = os.environ.get("WPT_BUILD")
    library = build or "%s/out/host" % ROOT
    classes = os.path.join(build, "wpt-java") if build else "%s/out/host/wpt-java" % ROOT
    scripts = os.path.join(build, "js") if build else "%s/src/js" % ROOT
    java = [os.path.join(os.path.expanduser("~/tools/jdk"), "bin", "java"), "-Xss64m", "-Djava.awt.headless=true",
            "-Dsun.awt.fontconfig=%s/out/fonts/fontconfig.properties" % ROOT, "-Djava.library.path=%s" % library,
            "-cp", classes, "dev.meliksah.browser.WptRunner", scripts, "%s/out/fonts" % ROOT]
    results = {}
    pending = [test for test in tests if not test.get("skip")]
    position = 0
    while position < len(pending):
        runner = subprocess.Popen(java, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, bufsize=1)
        while position < len(pending):
            test = pending[position]
            url = "http://127.0.0.1:%d%s" % (port, test["test"])
            if test["kind"] == "testharness":
                limit = timeout_ms * (3 if test.get("long") else 1)
                line = "testharness %s %d\n" % (url, limit)
            else:
                line = "reftest %s %s http://127.0.0.1:%d%s %s %s\n" % (url, test["match"], port, test["reference"], test["fuzzy"][0], test["fuzzy"][1])
                limit = 10000
            try:
                runner.stdin.write(line)
                runner.stdin.flush()
            except BrokenPipeError:
                break
            # A watchdog: a test that hangs the JVM (a native busy loop) is killed.
            answer = [None]

            def reader():
                answer[0] = runner.stdout.readline()

            thread = threading.Thread(target=reader, daemon=True)
            thread.start()
            thread.join(limit / 1000.0 + 30)
            if thread.is_alive() or not answer[0]:
                runner.kill()
                results[test["test"]] = dict(test, outcome="CRASH" if not thread.is_alive() else "HANG")
                position += 1
                break
            try:
                record = json.loads(answer[0])
            except ValueError:
                record = {"error": "unparsable: " + answer[0][:200]}
            record.pop("test", None)  # the runner's copy is the full URL; keep the path
            results[test["test"]] = dict(test, **record)
            position += 1
            if progress and position % 50 == 0:
                print("  %d / %d" % (position, len(pending)), file=sys.stderr, flush=True)
        try:
            runner.stdin.close()
        except BrokenPipeError:
            pass
        runner.wait(timeout=30)
    return results


def classify(record):
    """(tests passed?, subtests passed, subtests failed, failure causes list)"""
    if record.get("skip"):
        return None
    causes = []
    if record["kind"] == "reftest":
        if record.get("result") == "PASS":
            return True, 0, 0, []
        cause = record.get("outcome") or record.get("error") or "reftest pixels differ"
        return False, 0, 0, [cause]
    if "results" not in record:
        cause = record.get("outcome") or record.get("error") or record.get("message") or "no results"
        return False, 0, 0, [cause]
    results = record["results"]
    passed = sum(1 for test in results["tests"] if test["status"] == 0)
    failed = len(results["tests"]) - passed
    if results["status"] != 0:
        causes.append("harness %s: %s" % (HARNESS_STATUS.get(results["status"], results["status"]), results.get("message") or ""))
    for test in results["tests"]:
        if test["status"] != 0:
            causes.append("%s: %s" % (SUBTEST_STATUS.get(test["status"], test["status"]), test.get("message") or ""))
    ok = results["status"] == 0 and failed == 0 and len(results["tests"]) > 0
    return ok, passed, failed, causes


def cause_key(cause):
    """A failure cause, made coarse enough to group: missing APIs and type errors by the
    name they mention; anything else by its status and the assertion or error kind (the
    text before the message's first colon)."""
    cause = cause.strip().replace("\n", " ")
    for pattern in (r"([\w.]+) is not defined", r"([\w.]+) is not a function", r"([\w.]+) is not a constructor",
                    r"cannot read property '(\w+)'", r"Cannot read properties of \w+ \(reading '(\w+)'\)"):
        match = re.search(pattern, cause, re.I)
        if match:
            return match.group(0)[-90:]
    status, _, rest = cause.partition(": ")
    head = rest.split(":", 1)[0].strip()
    head = re.sub(r"\d+", "N", head)
    return ("%s: %s" % (status, head))[:100]


def load_results(path):
    """A results file as write_reports leaves it (.json.gz) or plain .json."""
    opener = gzip.open if path.endswith(".gz") else open
    with opener(path, "rt", encoding="utf-8") as handle:
        return json.load(handle)["tests"]


def write_reports(results, tests, out):
    # Gzipped: a full run's JSON is ~23 MB of mostly repeated failure messages, ~1 MB packed.
    with gzip.open(out + ".json.gz", "wt", encoding="utf-8", compresslevel=9) as handle:
        json.dump({"tests": [results.get(test["test"], test) for test in tests]}, handle, indent=0, sort_keys=True)
    per_dir = collections.OrderedDict()
    causes = collections.Counter()
    cause_dirs = collections.defaultdict(set)
    skips = collections.Counter()
    for test in tests:
        record = results.get(test["test"], test)
        row = per_dir.setdefault(test["dir"], collections.Counter())
        if record.get("skip"):
            row["skipped"] += 1
            skips[(test["dir"], record["skip"])] += 1
            continue
        verdict = classify(record)
        row["tests"] += 1
        row["passed" if verdict[0] else "failed"] += 1
        row["subtests passed"] += verdict[1]
        row["subtests failed"] += verdict[2]
        for cause in set(cause_key(cause) for cause in verdict[3]):
            causes[cause] += 1
            cause_dirs[cause].add(test["dir"])
    lines = ["| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |", "|---|---:|---:|---:|---:|---:|---:|"]
    total = collections.Counter()
    for directory, row in per_dir.items():
        lines.append("| %s | %d | %d | %d | %d | %d | %d |" % (directory, row["tests"], row["passed"], row["failed"], row["skipped"],
                                                           row["subtests passed"], row["subtests failed"]))
        total.update(row)
    lines.append("| **total** | %d | %d | %d | %d | %d | %d |" % (total["tests"], total["passed"], total["failed"], total["skipped"],
                                                                   total["subtests passed"], total["subtests failed"]))
    skip_lines = ["| directory | reason | tests |", "|---|---|---:|"]
    for (directory, reason), count in sorted(skips.items()):
        skip_lines.append("| %s | %s | %d |" % (directory, reason, count))
    cause_lines = ["| tests | cause | directories |", "|---:|---|---|"]
    for cause, count in causes.most_common(20):
        cause_lines.append("| %d | %s | %s |" % (count, cause.replace("|", "\\|").replace("\n", " "), ", ".join(sorted(cause_dirs[cause]))))
    with open(out + ".md", "w", encoding="utf-8") as handle:
        handle.write("## Results\n\n" + "\n".join(lines) + "\n\nA test passes when its harness finished OK and every subtest passed (reftests: the "
                     "pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.\n\n## Skipped\n\n" +
                     "\n".join(skip_lines) + "\n\n## Top 20 failure causes (tests affected)\n\n" + "\n".join(cause_lines) + "\n")
    return total


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=os.path.expanduser("~/tools/wpt"))
    parser.add_argument("--out")
    parser.add_argument("--timeout", type=int, default=4000)
    parser.add_argument("--list")
    parser.add_argument("--expect")
    parser.add_argument("--write-expect")
    parser.add_argument("--combine", nargs="*", help="result JSON files from earlier runs, merged into --out")
    parser.add_argument("--diff", nargs=2, metavar=("BEFORE", "AFTER"), help="compare two results files, per directory and per test")
    parser.add_argument("directories", nargs="*")
    arguments = parser.parse_args()
    if arguments.diff:
        before = {record["test"]: record for record in load_results(arguments.diff[0])}
        after = {record["test"]: record for record in load_results(arguments.diff[1])}
        rows = collections.OrderedDict()
        fixed = []
        broken = []
        for path in sorted(set(before) | set(after)):
            old_verdict = classify(before[path]) if path in before else None
            new_verdict = classify(after[path]) if path in after else None
            directory = (after.get(path) or before.get(path))["dir"]
            row = rows.setdefault(directory, [0, 0, 0, 0])
            row[0] += 1 if old_verdict and old_verdict[0] else 0
            row[1] += 1 if new_verdict and new_verdict[0] else 0
            row[2] += old_verdict[1] if old_verdict else 0
            row[3] += new_verdict[1] if new_verdict else 0
            if old_verdict and new_verdict and old_verdict[0] != new_verdict[0]:
                (fixed if new_verdict[0] else broken).append(path)
        print("| directory | tests passed before | after | subtests passed before | after |")
        print("|---|---:|---:|---:|---:|")
        for directory, row in rows.items():
            print("| %s | %d | %d | %d | %d |" % (directory, row[0], row[1], row[2], row[3]))
        totals = [sum(row[index] for row in rows.values()) for index in range(4)]
        print("| **total** | %d | %d | %d | %d |" % tuple(totals))
        print("\nnewly passing: %d, newly failing: %d" % (len(fixed), len(broken)))
        for path in broken:
            print("  newly failing: " + path)
        return 0
    if arguments.combine:
        results = {}
        tests = []
        for path in arguments.combine:
            for record in load_results(path):
                tests.append(record)
                results[record["test"]] = record
        total = write_reports(results, tests, arguments.out)
        print("combined %d files: %d tests run, %d passed, %d failed, %d skipped; subtests %d passed %d failed" % (
            len(arguments.combine), total["tests"], total["passed"], total["failed"], total["skipped"], total["subtests passed"], total["subtests failed"]))
        return 0
    if arguments.list:
        with open(arguments.list, encoding="utf-8") as handle:
            wanted = [line.strip() for line in handle if line.strip() and not line.startswith("#")]
        directories = sorted(set(path.strip("/").split("/")[0] if not path.startswith("/html/") and not path.startswith("/css/") else
                                 "/".join(path.strip("/").split("/")[:2]) for path in wanted))
        everything = {test["test"]: test for test in discover(arguments.root, directories)}
        tests = [everything[path] for path in wanted if path in everything]
    else:
        tests = discover(arguments.root, arguments.directories)
    port = free_port()
    server = subprocess.Popen([sys.executable, os.path.join(HERE, "server.py"), arguments.root, str(port)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(50):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        started = time.time()
        results = run_tests(tests, arguments.root, port, arguments.timeout, progress=not arguments.expect)
        elapsed = time.time() - started
    finally:
        server.kill()
    if arguments.out:
        total = write_reports(results, tests, arguments.out)
        print("ran %d tests in %.0f s: %d passed, %d failed, %d skipped; subtests %d passed %d failed" % (
            total["tests"], elapsed, total["passed"], total["failed"], total["skipped"], total["subtests passed"], total["subtests failed"]))
    if arguments.write_expect or arguments.expect:
        summary = {}
        for test in tests:
            record = results.get(test["test"], test)
            verdict = classify(record)
            summary[test["test"]] = None if verdict is None else {"pass": bool(verdict[0]), "subtests_passed": verdict[1]}
        if arguments.write_expect:
            with open(arguments.write_expect, "w", encoding="utf-8") as handle:
                json.dump(summary, handle, indent=1, sort_keys=True)
            print("expectations written: %d tests" % len(summary))
            return 0
        with open(arguments.expect, encoding="utf-8") as handle:
            expected = json.load(handle)
        regressions = []
        improved = 0
        counts = collections.Counter()
        for path, now in summary.items():
            before = expected.get(path)
            if now is None:
                counts["skipped"] += 1
                continue
            counts["passed" if now["pass"] else "failed"] += 1
            if before is None:
                continue
            if (before["pass"] and not now["pass"]) or now["subtests_passed"] < before["subtests_passed"]:
                regressions.append(path)
            elif now["subtests_passed"] > before["subtests_passed"] or (now["pass"] and not before["pass"]):
                improved += 1
        for path in regressions:
            print("REGRESSION %s (expected %s, got %s)" % (path, expected.get(path), summary[path]))
        print("suite wpt_fast: passed %d failed %d skipped %d (regressions %d, improved %d)" % (counts["passed"], counts["failed"], counts["skipped"],
                                                                                              len(regressions), improved))
        return 1 if regressions else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
