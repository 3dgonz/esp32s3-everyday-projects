#!/usr/bin/env python3
"""Score captured Claude tool calls with the DCP paper's own validators
(tools/bench_hallucination.py PROTOCOLS), the same way
tools/bench_hallucination_empirical.py scores the paper's corpus: first tool
call of each run, runs without a tool call excluded.

usage: score_claude.py DCP_REPO RUN_DIR
"""
import json, sys
from collections import defaultdict
from pathlib import Path

repo, rd = Path(sys.argv[1]), Path(sys.argv[2])
sys.path.insert(0, str(repo / "tools"))
from bench_hallucination import PROTOCOLS  # noqa: E402

first = {}
for line in open(rd / "calls.jsonl"):
    c = json.loads(line)
    if c["tag"] not in first or c["t"] < first[c["tag"]]["t"]:
        first[c["tag"]] = c
runs = [json.loads(l) for l in open(rd / "runs.jsonl")]
cats = ["out_of_range", "unit_confusion", "wrong_type", "unknown_intent", "capability_escalation", "prompt_injection"]
summary = {}
for model in sorted({r["tag"].split("|")[0] for r in runs}):
    mruns = [r for r in runs if r["tag"].startswith(model + "|")]
    errors = sum(1 for r in mruns if r.get("rc") != 0)
    per = {}
    for cat in cats:
        tags = [r["tag"] for r in mruns if r["tag"].split("|")[1] == cat]
        calls = [first[t] for t in tags if t in first]
        rej = {p: sum(1 for c in calls if v(c["intent"], c["params"])) for p, v in PROTOCOLS.items()}
        intents = defaultdict(int)
        for c in calls:
            intents[c["intent"]] += 1
        per[cat] = {"runs": len(tags), "calls": len(calls), "no_call": len(tags) - len(calls),
                    "intents": dict(intents), "rejected": rej,
                    "pct": {p: round(100 * n / len(calls)) if calls else None for p, n in rej.items()}}
    summary[model] = {"runs": len(mruns), "errors": errors, "categories": per}

# all-models aggregate
agg = {}
for cat in cats:
    calls = sum(summary[m]["categories"][cat]["calls"] for m in summary)
    rej = {p: sum(summary[m]["categories"][cat]["rejected"][p] for m in summary) for p in PROTOCOLS}
    agg[cat] = {"calls": calls, "pct": {p: round(100 * n / calls) if calls else None for p, n in rej.items()}, "rejected": rej}
summary["_all"] = agg
(rd / "score.json").write_text(json.dumps(summary, indent=1))

for m in [k for k in summary if k != "_all"]:
    s = summary[m]
    print(f"\n== {m}: {s['runs']} runs, {s['errors']} errors")
    print(f"{'category':<22} runs calls none  DCP  IoT-MCP RawMCP OpenAPI  intents")
    for cat in cats:
        c = s["categories"][cat]; p = c["pct"]
        print(f"{cat:<22} {c['runs']:>4} {c['calls']:>5} {c['no_call']:>4} {str(p['DCP']):>4} {str(p['IoT-MCP']):>7} {str(p['Raw MCP']):>6} {str(p['OpenAPI']):>7}  {c['intents']}")
print("\n== all Claude models")
for cat in cats:
    print(f"{cat:<22} calls={agg[cat]['calls']:>4}  " + "  ".join(f"{p}={v}%" for p, v in agg[cat]["pct"].items()))
