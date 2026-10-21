// Micro-benchmarks for "where is the interpreter-vs-JIT gap largest". Byte-identical source
// under QuickJS (qjs_bench run) and node; run.sh prepends the engine shim (print, now, ENGINE).
//
// Each benchmark is a function of a size n returning a checksum, so no engine can drop the
// work as dead code. Two numbers per benchmark:
//   cold_ms  - the very first call at a small fixed size, nothing compiled or warmed yet.
//              This is what code that runs once (page startup, an event handler fired a few
//              times) costs. It includes V8's lazy compile of the function.
//   cold_eval_ms - the same first call, but on a fresh copy of the function made from its source
//              text with indirect eval, so the time includes compiling it in both engines.
//              QuickJS compiles the whole file eagerly before anything runs, so plain cold_ms
//              leaves its compile out while V8's lazy compile is inside; this column is the fair one.
//   warm_us  - per-unit time after calibration (samples of >= 50 ms, median of 7), the
//              steady state a JIT is built for.
// Sizes are per-benchmark "units" so warm_us is comparable across engines, not across rows.

var BENCHMARKS = [];
function bench(name, coldSize, body) {
    BENCHMARKS.push({ name: name, coldSize: coldSize, body: body });
}

// ---- property access ----------------------------------------------------------------------

bench("prop_monomorphic", 2000, function (n) {
    var points = [];
    for (var i = 0; i < 64; i++) points.push({ x: i, y: i * 2, z: 1 });
    var sum = 0;
    for (var k = 0; k < n; k++) {
        var p = points[k & 63];
        sum += p.x + p.y + p.z;
    }
    return sum;
});

bench("prop_polymorphic4", 2000, function (n) {
    var objects = [];
    for (var i = 0; i < 64; i++) {
        var shape = i & 3;
        if (shape === 0) objects.push({ x: i, a: 1 });
        else if (shape === 1) objects.push({ b: 1, x: i });
        else if (shape === 2) objects.push({ c: 1, d: 2, x: i });
        else objects.push({ x: i, e: 1, f: 2, g: 3 });
    }
    var sum = 0;
    for (var k = 0; k < n; k++) sum += objects[k & 63].x;
    return sum;
});

bench("prop_megamorphic", 2000, function (n) {
    var objects = [];
    for (var i = 0; i < 64; i++) {
        var o = {};
        o["k" + i] = i;
        o.x = i;
        objects.push(o);
    }
    var sum = 0;
    for (var k = 0; k < n; k++) sum += objects[k & 63].x;
    return sum;
});

bench("proto_chain_method", 2000, function (n) {
    class Base { value() { return this.v; } }
    class Middle extends Base {}
    class Leaf extends Middle { constructor(v) { super(); this.v = v; } }
    var leaves = [];
    for (var i = 0; i < 16; i++) leaves.push(new Leaf(i));
    var sum = 0;
    for (var k = 0; k < n; k++) sum += leaves[k & 15].value();
    return sum;
});

// ---- calls --------------------------------------------------------------------------------

bench("call_small_function", 2000, function (n) {
    function add(a, b) { return a + b; }
    var sum = 0;
    for (var k = 0; k < n; k++) sum = add(sum, k) | 0;
    return sum;
});

bench("closure_counter", 2000, function (n) {
    function makeCounter() {
        var count = 0;
        return function (step) { count += step; return count; };
    }
    var counters = [makeCounter(), makeCounter(), makeCounter(), makeCounter()];
    var sum = 0;
    for (var k = 0; k < n; k++) sum = counters[k & 3](1);
    return sum;
});

bench("closure_create", 500, function (n) {
    var sum = 0;
    for (var k = 0; k < n; k++) {
        var f = function () { return k; };
        sum += f();
    }
    return sum;
});

bench("arguments_spread_call", 500, function (n) {
    function sum3(a, b, c) { return a + b + c; }
    var args = [1, 2, 3];
    var sum = 0;
    for (var k = 0; k < n; k++) sum += sum3(...args);
    return sum;
});

// ---- numbers ------------------------------------------------------------------------------

bench("numeric_int_loop", 5000, function (n) {
    var sum = 0;
    for (var k = 0; k < n; k++) sum = (sum + ((k * 31) ^ (k >> 3))) | 0;
    return sum;
});

bench("numeric_float_loop", 5000, function (n) {
    var sum = 0.5;
    for (var k = 0; k < n; k++) sum = sum * 0.999 + k * 0.001;
    return sum;
});

bench("typed_array_sum", 5000, function (n) {
    var data = new Float64Array(1024);
    for (var i = 0; i < 1024; i++) data[i] = i * 0.5;
    var sum = 0;
    for (var k = 0; k < n; k++) sum += data[k & 1023];
    return sum;
});

// ---- strings ------------------------------------------------------------------------------

bench("string_concat_plus", 500, function (n) {
    var text = "";
    for (var k = 0; k < n; k++) text += "item" + (k & 7) + ",";
    return text.length;
});

bench("string_array_join", 500, function (n) {
    var parts = [];
    for (var k = 0; k < n; k++) parts.push("item" + (k & 7));
    return parts.join(",").length;
});

bench("template_literal_html", 200, function (n) {
    var total = 0;
    for (var k = 0; k < n; k++) {
        var done = (k & 1) === 1;
        var html = `<li data-id="${k}" class="${done ? "completed" : ""}"><div class="view"><input class="toggle" type="checkbox" ${done ? "checked" : ""}><label>Todo ${k}</label><button class="destroy"></button></div></li>`;
        total += html.length;
    }
    return total;
});

bench("string_replace_regex", 200, function (n) {
    var source = "Something to do <b>now</b> & then \"quoted\" 'single' text";
    var total = 0;
    for (var k = 0; k < n; k++) {
        total += source.replace(/[&<>"'`]/g, function (c) { return "&#" + c.charCodeAt(0) + ";"; }).length;
    }
    return total;
});

bench("string_index_compare", 500, function (n) {
    var words = ["alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta", "theta"];
    var count = 0;
    for (var k = 0; k < n; k++) {
        var w = words[k & 7];
        if (w.indexOf("ta") >= 0) count++;
        if (w === "gamma") count++;
        if (w.startsWith("e")) count++;
    }
    return count;
});

// ---- arrays -------------------------------------------------------------------------------

bench("array_push_index", 2000, function (n) {
    var array = [];
    for (var k = 0; k < n; k++) array.push(k);
    var sum = 0;
    for (var i = 0; i < array.length; i++) sum += array[i];
    return sum;
});

bench("array_map_filter_reduce", 500, function (n) {
    var source = [];
    for (var i = 0; i < 100; i++) source.push({ id: i, done: (i & 1) === 1 });
    var total = 0;
    for (var k = 0; k < n; k += 100) {
        total += source.filter(function (t) { return !t.done; }).map(function (t) { return t.id; }).reduce(function (a, b) { return a + b; }, 0);
    }
    return total;
});

// ---- allocation and object graphs -----------------------------------------------------------

bench("alloc_small_objects", 2000, function (n) {
    var keep = null;
    var sum = 0;
    for (var k = 0; k < n; k++) {
        var o = { a: k, b: k + 1, next: keep };
        if ((k & 15) === 0) keep = null; else keep = o;
        sum += o.b;
    }
    return sum;
});

// #56: the property-add path the React-Redux and Stockcharts profiles spend 7-11 % in. A
// wider literal created and dropped at one site (React elements, props objects, actions), and
// the two ways transpiled code copies props: a for-in copy (Object.assign polyfills, _extends)
// and Babel's _objectSpread (Object.keys + defineProperty when the key exists).
bench("object_literal_wide", 2000, function (n) {
    var sum = 0;
    for (var k = 0; k < n; k++) {
        var o = { type: "div", key: null, ref: null, props: k, owner: null, store: k + 1, index: k & 7, flags: 0 };
        sum += o.store + o.index;
    }
    return sum;
});

bench("object_for_in_copy", 1000, function (n) {
    var source = { id: 1, title: "t", completed: false, editing: false, order: 3, owner: null };
    var sum = 0;
    for (var k = 0; k < n; k++) {
        var copy = {};
        for (var key in source) copy[key] = source[key];
        copy.order = k;
        sum += copy.order;
    }
    return sum;
});

bench("object_spread_babel", 500, function (n) {
    function defineProperty(obj, key, value) {
        if (key in obj) Object.defineProperty(obj, key, { value: value, enumerable: true, configurable: true, writable: true });
        else obj[key] = value;
        return obj;
    }
    function objectSpread(target) {
        for (var i = 1; i < arguments.length; i++) {
            var source = arguments[i];
            Object.keys(source).forEach(function (key) { defineProperty(target, key, source[key]); });
        }
        return target;
    }
    var state = { visibilityFilter: "all", todos: null, editing: -1, count: 0 };
    var sum = 0;
    for (var k = 0; k < n; k++) {
        var next = objectSpread({}, state, { count: k });
        sum += next.count;
    }
    return sum;
});

// A DOM written in JS: nodes with parent/children/attributes, built then walked. Stands in for
// framework-side object graphs (vnodes, fibers, reactive dependency graphs).
function Node(tag) {
    this.tag = tag;
    this.parent = null;
    this.children = [];
    this.attributes = new Map();
    this.className = "";
}
Node.prototype.append = function (child) { child.parent = this; this.children.push(child); return child; };
function buildTree(fanout, depth) {
    var root = new Node("div");
    var frontier = [root];
    for (var level = 0; level < depth; level++) {
        var next = [];
        for (var i = 0; i < frontier.length; i++) {
            for (var j = 0; j < fanout; j++) {
                var child = frontier[i].append(new Node(j & 1 ? "span" : "li"));
                child.className = j === 0 ? "first" : "item";
                child.attributes.set("data-id", String(j));
                next.push(child);
            }
        }
        frontier = next;
    }
    return root;
}
function countMatching(node, className) {
    var count = node.className === className ? 1 : 0;
    for (var i = 0; i < node.children.length; i++) count += countMatching(node.children[i], className);
    return count;
}

// The eval'd copies in measure() resolve free names through the global object; node runs this
// file as a CommonJS module where top-level declarations are not globals.
globalThis.Node = Node;
globalThis.buildTree = buildTree;
globalThis.countMatching = countMatching;

bench("dom_graph_build", 1, function (n) {
    var total = 0;
    for (var k = 0; k < n; k++) total += buildTree(4, 4).children.length;
    return total;
});

bench("dom_graph_walk", 1, function (n) {
    var root = buildTree(4, 5);
    var total = 0;
    for (var k = 0; k < n; k++) total += countMatching(root, "first");
    return total;
});

// Keyed children diff, the core of every virtual-DOM framework's update.
bench("vdom_keyed_diff", 1, function (n) {
    function vnode(key, text) { return { key: key, tag: "li", props: { className: key & 1 ? "odd" : "even" }, text: text }; }
    var total = 0;
    for (var k = 0; k < n; k++) {
        var before = [];
        var after = [];
        for (var i = 0; i < 100; i++) before.push(vnode(i, "t" + i));
        for (var j = 0; j < 100; j++) after.push(vnode((j + k) % 101, "t" + j));
        var index = new Map();
        for (var b = 0; b < before.length; b++) index.set(before[b].key, before[b]);
        var patches = 0;
        for (var a = 0; a < after.length; a++) {
            var old = index.get(after[a].key);
            if (!old) patches++;
            else if (old.text !== after[a].text || old.props.className !== after[a].props.className) patches++;
        }
        total += patches;
    }
    return total;
});

bench("json_roundtrip", 1, function (n) {
    var todos = [];
    for (var i = 0; i < 100; i++) todos.push({ id: "id-" + i, title: "Something to do " + i, completed: (i & 1) === 1 });
    var total = 0;
    for (var k = 0; k < n; k++) total += JSON.parse(JSON.stringify(todos)).length;
    return total;
});

// ---- harness ------------------------------------------------------------------------------

function measure(entry) {
    var source = "(" + entry.body.toString() + ")";
    var start = now();
    var fresh = (0, eval)(source);
    fresh(entry.coldSize);
    var coldEvalMs = now() - start;
    start = now();
    var check = entry.body(entry.coldSize);
    var coldMs = now() - start;
    var size = entry.coldSize;
    var elapsed = 0;
    while (true) {
        start = now();
        check = entry.body(size);
        elapsed = now() - start;
        if (elapsed >= 50) break;
        size *= elapsed < 5 ? 8 : 2;
    }
    var samples = [];
    for (var s = 0; s < 7; s++) {
        start = now();
        check = entry.body(size);
        samples.push((now() - start) * 1000 / size);
    }
    samples.sort(function (a, b) { return a - b; });
    return { coldEvalMs: coldEvalMs, coldMs: coldMs, warmUs: samples[3], size: size, check: check };
}

var only = typeof ONLY === "string" ? ONLY : null;
// SKIP: names left out (pgo.sh trains without its held-out loops).
var skip = typeof SKIP === "object" && SKIP ? SKIP : [];
for (var b = 0; b < BENCHMARKS.length; b++) {
    if (only && BENCHMARKS[b].name !== only) continue;
    if (skip.indexOf(BENCHMARKS[b].name) >= 0) continue;
    var result = measure(BENCHMARKS[b]);
    print(JSON.stringify({ engine: ENGINE, name: BENCHMARKS[b].name, cold_ms: +result.coldMs.toFixed(4), cold_eval_ms: +result.coldEvalMs.toFixed(4), warm_us: +result.warmUs.toFixed(5), size: result.size, check: String(result.check) }));
}
