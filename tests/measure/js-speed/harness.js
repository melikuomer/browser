// Engine-neutral timing harness. The engine prelude provides print(text) and
// now() (milliseconds, monotonic). Each benchmark: warm-up runs, then SAMPLES
// samples of INNER runs each; one JSON line per benchmark with ms per run per
// sample. The C runner and node run byte-identical source (run.sh concatenates).
var SAMPLES = 7;
var benchmarks = [];

// Octane's registration API, reduced to what the five suites use.
function Benchmark(name, doWarmup, doDeterministic, deterministicIterations, run, setup, tearDown) {
    this.name = name;
    this.run = run;
    this.setup = setup || function () {};
    this.tearDown = tearDown || function () {};
}
function BenchmarkSuite(name, reference, list) {
    for (var index = 0; index < list.length; index++)
        benchmarks.push({ name: list[index].name, setup: list[index].setup, run: list[index].run, tearDown: list[index].tearDown, inner: 0 });
}
var alert = function (message) { throw new Error(message); };

function addBenchmark(name, setup, run, tearDown, inner) {
    benchmarks.push({ name: name, setup: setup, run: run, tearDown: tearDown, inner: inner });
}

// Inner count: grow until one sample takes >= 50 ms on this engine, so timer
// resolution never matters; the count is printed with the result.
function runAll(engine) {
    for (var index = 0; index < benchmarks.length; index++) {
        var benchmark = benchmarks[index];
        benchmark.setup();
        var inner = benchmark.inner || 1;
        for (;;) {
            var start = now();
            for (var warm = 0; warm < inner; warm++)
                benchmark.run();
            if (now() - start >= 50 || benchmark.inner)
                break;
            inner *= 2;
        }
        var samples = [];
        for (var sample = 0; sample < SAMPLES; sample++) {
            var begin = now();
            for (var run = 0; run < inner; run++)
                benchmark.run();
            samples.push((now() - begin) / inner);
        }
        benchmark.tearDown();
        samples.sort(function (a, b) { return a - b; });
        print(JSON.stringify({ engine: engine, name: benchmark.name, inner: inner, median_ms: samples[samples.length >> 1], samples_ms: samples }));
    }
}
