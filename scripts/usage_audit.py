#!/usr/bin/env python3
"""Where did your Claude usage go? Read-only over ~/.agentty/threads.

    DAYS=14 scripts/usage_audit.py

See docs/design/prompt-cache.md.

Subscription limits meter roughly like API cost, so weight tokens the way the
API prices them (relative to base input = 1): cache read 0.1, cache write 2.0
(1h TTL; 1.25 for 5m), output 5. Weights are relative, so the shares hold
whatever the absolute price is.
"""
import glob, json, os, sys, time, collections

D = os.environ.get("AGENTTY_THREADS_DIR", os.path.expanduser("~/.agentty/threads"))
since = time.time() - float(os.environ.get("DAYS", "7")) * 86400
W = {"in": 1.0, "cache_r": 0.1, "cache_w": 2.0, "out": 5.0}

tot = collections.Counter()
by_model = collections.defaultdict(collections.Counter)
by_effort = collections.defaultdict(collections.Counter)
by_role = collections.defaultdict(collections.Counter)
by_thread = collections.Counter()
turns = 0
# Per request: how big was the prefix that was WRITTEN rather than read?
miss_hist = collections.Counter()
bust_events = 0          # requests that wrote > 20k tokens of cache
bust_tokens = 0
reads_per_req = []
ctx_sizes = []
subagent = collections.Counter()

def cost(t):
    return sum(W[k] * t.get(k, 0) for k in W)

for f in glob.glob(os.path.join(D, "*.jsonl")):
    if os.path.getmtime(f) < since:
        continue
    try:
        fh = open(f, encoding="utf-8", errors="replace")
    except OSError:
        continue
    with fh:
        for line in fh:
            if '"telemetry"' not in line:
                continue
            try:
                m = json.loads(line)
            except Exception:
                continue
            if m.get("timestamp", 0) < since:
                continue
            t = m.get("telemetry") or {}
            if not t:
                continue
            turns += 1
            c = {k: t.get(k, 0) for k in ("in", "out", "cache_r", "cache_w", "reasoning")}
            for k, v in c.items():
                tot[k] += v
            w = cost(c)
            tot["cost"] += w
            model = m.get("served_model") or "(picker)"
            by_model[model]["cost"] += w
            by_model[model]["n"] += 1
            by_effort[m.get("served_effort") or "(unset)"]["cost"] += w
            by_role[m.get("served_role") or "(none)"]["cost"] += w
            by_thread[os.path.basename(f)] += w
            ctx = c["in"] + c["cache_r"] + c["cache_w"]
            ctx_sizes.append(ctx)
            if c["cache_w"] > 20000:
                bust_events += 1
                bust_tokens += c["cache_w"]
            # subagent tool calls on this message
            for tc in m.get("tool_calls") or []:
                if tc.get("name") == "task":
                    subagent["task_calls"] += 1

if not turns:
    print("no telemetry in the last 7 days under", D)
    sys.exit(0)

def pct(x):
    return f"{100 * x / tot['cost']:5.1f}%"

print(f"requests with telemetry ({os.environ.get('DAYS', '7')}d): {turns}")
print(f"tokens  in={tot['in']:,}  cache_read={tot['cache_r']:,}  cache_write={tot['cache_w']:,}  out={tot['out']:,}  (reasoning {tot['reasoning']:,})")
print("cost share by token kind (API-relative weights):")
for k in ("cache_r", "cache_w", "in", "out"):
    print(f"  {k:8s} {pct(W[k] * tot[k])}")
hit = tot["cache_r"] / max(1, tot["cache_r"] + tot["cache_w"] + tot["in"])
print(f"prompt cache hit rate (by tokens): {100 * hit:.1f}%")
print(f"requests writing >20k cache tokens (prefix re-billed): {bust_events} ({bust_tokens:,} tokens, {pct(W['cache_w'] * bust_tokens)} of cost)")
ctx_sizes.sort()
q = lambda p: ctx_sizes[min(len(ctx_sizes) - 1, int(p * len(ctx_sizes)))]
print(f"context per request: median {q(0.5):,}  p90 {q(0.9):,}  max {ctx_sizes[-1]:,}")
print(f"subagent (task) calls: {subagent['task_calls']}")
print("by model:")
for k, v in sorted(by_model.items(), key=lambda kv: -kv[1]["cost"])[:6]:
    print(f"  {k:40s} {pct(v['cost'])}  ({int(v['n'])} requests)")
print("by effort:")
for k, v in sorted(by_effort.items(), key=lambda kv: -kv[1]["cost"]):
    print(f"  {k:10s} {pct(v['cost'])}")
print("by smart-mode role:")
for k, v in sorted(by_role.items(), key=lambda kv: -kv[1]["cost"]):
    print(f"  {k:14s} {pct(v['cost'])}")
print("top threads:")
for k, v in by_thread.most_common(5):
    print(f"  {k}  {pct(v)}")
