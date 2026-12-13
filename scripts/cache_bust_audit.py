#!/usr/bin/env python3
"""Why is the prompt cache re-written? For consecutive Claude requests in one
thread, how much of the previous prompt failed to be read back, and after
what gap. Read-only.

    DAYS=14 scripts/cache_bust_audit.py

See docs/design/prompt-cache.md."""
import glob, json, os, time, collections

D = os.environ.get("AGENTTY_THREADS_DIR", os.path.expanduser("~/.agentty/threads"))
since = time.time() - float(os.environ.get("DAYS", "7")) * 86400
gap_bucket = collections.Counter()
gap_tokens = collections.Counter()
lost_shape = collections.Counter()
first_req = 0
first_tok = 0
examples = []
for f in glob.glob(os.path.join(D, "*.jsonl")):
    if os.path.getmtime(f) < since:
        continue
    prev = None
    prev_ts = None
    with open(f, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            try:
                m = json.loads(line)
            except Exception:
                continue
            t = m.get("telemetry")
            if not t or "claude" not in (m.get("served_model") or ""):
                continue
            ts = m.get("timestamp", 0)
            if ts < since:
                continue
            r, w, i = t.get("cache_r", 0), t.get("cache_w", 0), t.get("in", 0)
            ctx = r + w + i
            if prev is None:
                first_req += 1
                first_tok += w
            elif w > 20000:
                gap = ts - prev_ts
                b = ("<5m" if gap < 300 else "5m-1h" if gap < 3600 else ">1h")
                gap_bucket[b] += 1
                gap_tokens[b] += w
                # read back less than the previous request's whole prompt?
                lost = prev - r
                frac = lost / prev if prev else 0
                shape = ("prefix kept, only new tail written" if frac < 0.02 else
                         "lost <25% of prior prompt" if frac < 0.25 else
                         "lost 25-90% of prior prompt" if frac < 0.9 else
                         "lost ~all of prior prompt")
                lost_shape[shape] += w
                if b == "<5m" and frac >= 0.25 and len(examples) < 6:
                    examples.append((os.path.basename(f), m.get("id"), prev, r, w, gap))
            prev, prev_ts = ctx, ts

tot = sum(gap_tokens.values())
print(f"thread-opening requests: {first_req} ({first_tok:,} cache-write tokens)")
print("big cache writes by gap since previous request:")
for b in ("<5m", "5m-1h", ">1h"):
    print(f"  {b:6s} {gap_bucket[b]:5d} requests  {gap_tokens[b]:>13,} tokens  {100*gap_tokens[b]/max(1,tot):5.1f}%")
print("what was lost (share of big-write tokens):")
for k, v in lost_shape.most_common():
    print(f"  {100*v/max(1,tot):5.1f}%  {k}")
print("examples (thread, msg, prev_prompt, read_back, written, gap_s):")
for e in examples:
    print("  ", e)
