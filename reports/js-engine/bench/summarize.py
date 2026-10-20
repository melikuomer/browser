"""Markdown tables from run.sh's JSON lines. Medians across rounds; ratios are QuickJS / V8-mode."""
import json
import statistics
import sys


def load(path):
    rows = []
    for line in open(path):
        line = line.strip()
        if line.startswith("{"):
            rows.append(json.loads(line))
    return rows


def ordered_unique(values):
    seen = []
    for value in values:
        if value not in seen:
            seen.append(value)
    return seen


def micro(rows):
    engines = ordered_unique(row["engine"] for row in rows)
    names = ordered_unique(row["name"] for row in rows)
    warm = {}
    cold = {}
    cold_eval = {}
    for row in rows:
        if "cold_eval_ms" in row:
            cold_eval.setdefault((row["name"], row["engine"]), []).append(row["cold_eval_ms"])
        warm.setdefault((row["name"], row["engine"]), []).append(row["warm_us"])
        cold.setdefault((row["name"], row["engine"]), []).append(row["cold_ms"])
    rounds = max(len(values) for values in warm.values())
    tables = [("warm (steady state)", warm, "us/unit"), ("cold (first call, small size, compile excluded for QuickJS)", cold, "ms")]
    if cold_eval:
        tables.append(("cold incl. compile (eval of the source, then first call)", cold_eval, "ms"))
    for title, table, unit in tables:
        print()
        print(f"### {title}, {unit}, median of {rounds} rounds")
        print()
        header = "| benchmark | " + " | ".join(engines) + " | " + " | ".join(f"QJS / {e}" for e in engines if e != "quickjs") + " |"
        print(header)
        print("|---" * (1 + len(engines) + len(engines) - 1) + "|")
        ratios = {e: [] for e in engines}
        for name in names:
            medians = {e: statistics.median(table[(name, e)]) for e in engines if (name, e) in table}
            cells = [f"{medians[e]:.4g}" for e in engines]
            ratio_cells = []
            for e in engines:
                if e == "quickjs":
                    continue
                ratio = medians["quickjs"] / medians[e] if medians[e] > 0 else float("nan")
                ratios[e].append(ratio)
                ratio_cells.append(f"{ratio:.2f}")
            print(f"| {name} | " + " | ".join(cells) + " | " + " | ".join(ratio_cells) + " |")
        geo = [f"{statistics.geometric_mean(ratios[e]):.2f}" for e in engines if e != "quickjs"]
        print("| geomean | " + " | ".join("" for _ in engines) + " | " + " | ".join(geo) + " |")


def compile_table(rows):
    files = ordered_unique(row["file"] for row in rows)
    print()
    print("| file | KB | QJS compile ms | QJS bytecode KB (stripped) | QJS read ms | V8 compile ms (lazy) | V8 jitless compile ms | V8 code-cache compile ms | V8 cache KB |")
    print("|---|---:|---:|---:|---:|---:|---:|---:|---:|")
    for path in files:
        def pick(engine):
            return [row for row in rows if row["file"] == path and row.get("engine") == engine]
        quickjs = pick("quickjs")
        v8 = pick("v8")
        jitless = pick("v8-jitless")
        cached = pick("v8-code-cache")
        short = path.split("/resources/")[-1]
        q = quickjs[0] if quickjs else {}
        cached_best = min((row["cached_compile_ms"] for row in cached), default=float("nan"))
        cache_kb = cached[0]["cache_bytes"] / 1024 if cached else float("nan")
        print(f"| {short} | {q.get('source_bytes', 0) / 1024:.0f} | {q.get('compile_ms_best', float('nan')):.2f} | "
              f"{q.get('bytecode_stripped_bytes', 0) / 1024:.0f} | {q.get('read_ms_best', float('nan')):.2f} | "
              f"{v8[0]['compile_ms_best'] if v8 else float('nan'):.2f} | {jitless[0]['compile_ms_best'] if jitless else float('nan'):.2f} | "
              f"{cached_best:.2f} | {cache_kb:.0f} |")
    print()
    print("All times are best of n. QJS compiles every function eagerly; V8 compiles the top level and pre-parses inner functions.")


if __name__ == "__main__":
    kind = sys.argv[1]
    rows = load(sys.argv[2])
    if kind == "micro":
        micro(rows)
    else:
        compile_table(rows)
