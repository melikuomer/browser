#!/usr/bin/env python3
# Static pass over the Speedometer 3.1 mirror: for each default workload, count
# the web-API tokens its scripts mention. A count says the bundle *names* the
# API, not that the measured path calls it (minified frameworks carry dead
# feature branches), so this table ranks gaps and the host probe confirms them.
#   scripts/speedometer-scan.py [mirror dir]  ->  markdown table on stdout
import os
import re
import sys

mirror = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures", "speedometer")
resources = os.path.join(mirror, "resources")

workloads = [
    ("ES5", "todomvc/vanilla-examples/javascript-es5/dist"),
    ("ES6-Webpack-CD", "todomvc/vanilla-examples/javascript-es6-webpack-complex/dist"),
    ("WebComponents", "todomvc/vanilla-examples/javascript-web-components/dist"),
    ("React-CD", "todomvc/architecture-examples/react-complex/dist"),
    ("React-Redux", "todomvc/architecture-examples/react-redux/dist"),
    ("Backbone", "todomvc/architecture-examples/backbone/dist"),
    ("Angular-CD", "todomvc/architecture-examples/angular-complex/dist"),
    ("Vue", "todomvc/architecture-examples/vue/dist"),
    ("jQuery", "todomvc/architecture-examples/jquery/dist"),
    ("Preact-CD", "todomvc/architecture-examples/preact-complex/dist"),
    ("Svelte-CD", "todomvc/architecture-examples/svelte-complex/dist"),
    ("Lit-CD", "todomvc/architecture-examples/lit-complex/dist"),
    ("News-Next", "newssite/news-next/dist"),
    ("News-Nuxt", "newssite/news-nuxt/dist"),
    ("CodeMirror", "editors/dist"),
    ("TipTap", "editors/dist"),
    ("Plot", "charts/dist"),
    ("Chartjs", "charts/dist"),
    ("Stockcharts", "react-stockcharts/build"),
    ("PerfDash", "perf.webkit.org/public"),
]
# editors/ and charts/ hold two workloads each; their entry chunks differ, so
# restrict those to the files named after the workload (plus shared chunks).
only = {"CodeMirror": "codemirror", "TipTap": "tiptap", "Plot": "plot", "Chartjs": "chartjs"}

tokens = [
    ("module script / import", r"type=\"module\"|\bimport\s*\(|^import |\bimport\{|\bexport\{"),
    ("customElements", r"customElements\.define"),
    ("attachShadow", r"attachShadow"),
    ("adoptedStyleSheets", r"adoptedStyleSheets"),
    ("<template>", r"createElement\(\"template\"\)|<template"),
    ("createComment", r"createComment"),
    ("createElementNS (SVG)", r"createElementNS"),
    ("canvas getContext", r"getContext\("),
    ("contenteditable", r"contenteditable|contentEditable"),
    ("getSelection / Range", r"getSelection|createRange"),
    ("MutationObserver", r"MutationObserver"),
    ("ResizeObserver", r"ResizeObserver"),
    ("MessageChannel", r"MessageChannel"),
    ("postMessage", r"postMessage"),
    ("requestAnimationFrame", r"requestAnimationFrame"),
    ("getBoundingClientRect", r"getBoundingClientRect"),
    ("getComputedStyle", r"getComputedStyle"),
    ("KeyboardEvent", r"KeyboardEvent"),
    ("MouseEvent", r"MouseEvent"),
    ("history.pushState", r"pushState"),
    ("insertAdjacent*", r"insertAdjacent"),
    ("TreeWalker", r"createTreeWalker"),
    ("Proxy", r"new Proxy"),
    ("WeakRef / FinalizationRegistry", r"WeakRef|FinalizationRegistry"),
    ("innerHTML", r"innerHTML"),
    ("classList", r"classList"),
]

print("| API | " + " | ".join(name for name, _ in workloads) + " |")
print("|---|" + "---|" * len(workloads))
counts = {}
for name, directory in workloads:
    text = []
    for folder, _, files in os.walk(os.path.join(resources, directory)):
        for file in files:
            if not file.endswith((".js", ".mjs", ".html")):
                continue
            if name in only:
                other = [value for key, value in only.items() if key != name and only[key] != only[name] and value in file]
                if other:
                    continue
            with open(os.path.join(folder, file), encoding="utf-8", errors="replace") as handle:
                text.append(handle.read())
    joined = "\n".join(text)
    counts[name] = [len(re.findall(pattern, joined, re.M)) for _, pattern in tokens]
for index, (label, _) in enumerate(tokens):
    print("| " + label + " | " + " | ".join(str(counts[name][index]) for name, _ in workloads) + " |")
