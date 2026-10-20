// V8's side of the compile benchmark (qjs_bench compile is QuickJS's side).
//   node --experimental-vm-modules node_compile.js <file.js> <n>
// Compile time of the source (V8 compiles lazily: top level fully, inner functions only
// pre-parsed), and the same with V8's code cache handed back in (what Chrome does for scripts
// it has seen before). A unique trailing comment per iteration defeats V8's in-isolate
// compilation cache, which would otherwise make every repeat free.
"use strict";
const fs = require("fs");
const vm = require("vm");
const path = process.argv[2];
const count = Number(process.argv[3] || 10);
const source = fs.readFileSync(path, "utf8");

let isModule = false;
try {
    new vm.Script(source + "\n//0", { filename: path });
} catch (error) {
    isModule = true;
}

function compile(text, cachedData) {
    if (isModule) return new vm.SourceTextModule(text, { identifier: path, cachedData });
    return new vm.Script(text, { filename: path, cachedData });
}

// Code cache: V8 keys it on the exact source, and a second compile of the same text in one
// isolate is served by the isolate's own compilation cache. So the consume is timed in a fresh
// process: "--produce <cache file>" writes the cache, "--consume <cache file>" times one
// compile with it (run.sh starts that process n times and takes the best).
const mode = process.argv[4];
const cachePath = process.argv[5];
if (mode === "--produce") {
    const first = compile(source);
    fs.writeFileSync(cachePath, first.createCachedData());
    process.exit(0);
}
if (mode === "--consume") {
    const cache = fs.readFileSync(cachePath);
    const start = process.hrtime.bigint();
    const compiled = compile(source, cache);
    const elapsed = Number(process.hrtime.bigint() - start) / 1e6;
    const rejected = isModule ? false : compiled.cachedDataRejected;
    console.log(JSON.stringify({ file: path, cached_compile_ms: +elapsed.toFixed(3), cache_bytes: cache.length, rejected: rejected }));
    process.exit(0);
}

let compileBest = Infinity;
let compileTotal = 0;
for (let i = 0; i < count; i++) {
    const text = source + "\n//" + i + "-" + Math.random();
    const start = process.hrtime.bigint();
    compile(text);
    const elapsed = Number(process.hrtime.bigint() - start) / 1e6;
    compileBest = Math.min(compileBest, elapsed);
    compileTotal += elapsed;
}

console.log(JSON.stringify({
    engine: "v8" + (process.execArgv.includes("--jitless") ? "-jitless" : ""),
    file: path, module: isModule ? 1 : 0, source_bytes: Buffer.byteLength(source),
    compile_ms_best: +compileBest.toFixed(3), compile_ms_mean: +(compileTotal / count).toFixed(3),
    n: count,
}));
