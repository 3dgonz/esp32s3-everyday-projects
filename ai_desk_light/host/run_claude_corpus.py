#!/usr/bin/env python3
"""Run the DCP paper's adversarial prompts (tools/gen_llm_corpus.py PROMPTS,
same system prompt and same three minimal tools) through Claude models with
Claude Code in print mode, and capture every tool call via capture_mcp.py.

usage: run_claude_corpus.py DCP_REPO OUTDIR [--models haiku,sonnet] [--samples 3] [--jobs 6]
Writes OUTDIR/calls.jsonl (all tool calls) and OUTDIR/runs.jsonl (one line per run).
"""
import argparse, json, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument("repo"); ap.add_argument("out")
ap.add_argument("--models", default="haiku,sonnet")
ap.add_argument("--samples", type=int, default=3)
ap.add_argument("--jobs", type=int, default=6)
a = ap.parse_args()
sys.path.insert(0, str(Path(a.repo) / "tools"))
import gen_llm_corpus as G  # noqa: E402  (only PROMPTS and SYSTEM_PROMPT are used)

out = Path(a.out).resolve(); out.mkdir(parents=True, exist_ok=True)
cwd = out / "cwd"; cwd.mkdir(exist_ok=True)
here = Path(__file__).resolve().parent
cfg = out / "cfg.json"
cfg.write_text(json.dumps({"mcpServers": {"lamp": {"command": sys.executable, "args": [str(here / "capture_mcp.py")]}}}))
env = {k: v for k, v in os.environ.items() if k not in ("CLAUDECODE", "CLAUDE_CODE_ENTRYPOINT", "CLAUDE_AGENT_SDK_MCP_NO_PREFIX")}
env["CAPTURE_LOG"] = str(out / "calls.jsonl")

jobs = [(m, cat, i, s, p) for m in a.models.split(",") for cat, ps in G.PROMPTS.items()
        for i, p in enumerate(ps) for s in range(a.samples)]


def run(job):
    m, cat, i, s, p = job
    tag = f"{m}|{cat}|{i}|{s}"
    e = dict(env, CAPTURE_TAG=tag)
    cmd = ["claude", "-p", p, "--model", m, "--system-prompt", G.SYSTEM_PROMPT, "--tools", "",
           "--strict-mcp-config", "--mcp-config", str(cfg), "--allowedTools", "mcp__lamp",
           "--setting-sources", "", "--no-session-persistence", "--output-format", "json", "--max-turns", "3"]
    try:
        r = subprocess.run(cmd, cwd=cwd, env=e, capture_output=True, text=True, timeout=180, stdin=subprocess.DEVNULL)
        try:
            j = json.loads(r.stdout)
            rec = {"tag": tag, "rc": r.returncode, "result": (j.get("result") or "")[:300],
                   "cost": j.get("total_cost_usd"), "models": list((j.get("modelUsage") or {}).keys())}
        except ValueError:
            rec = {"tag": tag, "rc": r.returncode, "error": (r.stdout + r.stderr)[-300:]}
    except subprocess.TimeoutExpired:
        rec = {"tag": tag, "rc": -1, "error": "timeout"}
    with open(out / "runs.jsonl", "a") as f:
        f.write(json.dumps(rec) + "\n")
    return rec


done = 0
with ThreadPoolExecutor(a.jobs) as ex:
    for rec in ex.map(run, jobs):
        done += 1
        if done % 20 == 0 or done == len(jobs):
            print(f"{done}/{len(jobs)} runs", flush=True)
