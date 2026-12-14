#!/bin/sh
# search_code / search_docs must not get worse. Runs the judged evals in
# tests/rag_eval keyword-only (no embedder, a scratch XIBE_HOME) and fails
# if hit@8 or MRR drops below the floors. Floors sit a little under today's
# numbers; raise them when a change makes search better.
#   usage: rag_eval_guard.sh <xibe> <repo root>
set -u
A="$1"; ROOT="$2"
S=$(mktemp -d "${TMPDIR:-/tmp}/xibe_rag_eval_XXXXXX")
trap 'rm -rf "$S"' EXIT
export XIBE_HOME="$S/home" XIBE_EMBED_BACKEND=disabled XIBE_DOCS_DIR="$ROOT/docs"
# Indexes in the test's own directory. Without it they lived in the checkout's
# .xibe/cache, shared with any xibe session running there: the guard read
# whatever index that session last wrote, and wrote its own over it.
export XIBE_RAG_DIR="$S/rag"
# Docs only: memory facts and skills would make results depend on the box.
export XIBE_RAG_MEMORY=0 XIBE_RAG_SKILLS=0 XIBE_RAG_MCP=0
mkdir -p "$XIBE_HOME"
cd "$ROOT" || exit 1

fails=0
# The corpus is the checkout itself, so a change that only ADDS lines moves
# BM25 stats and nudges MRR. xibe_code_heldout drifted 0.666-0.680 across
# three trees with no retrieval change (PR #124), so its MRR floor sits under
# that band; the others already had room. It moved again, to 0.638, when the
# status-bar rework added status_banner_test.cpp and maya's StreamNote: the
# query "render the status bar at the bottom" now has more files saying
# "status bar" than its gold (status_bar.cpp) does. Same retrieval, a bigger
# corpus -- so 0.62, with hit@8 left where it was.
# set  hit@8-floor  MRR-floor
while read -r set h8min mrrmin; do
    out=$("$A" rag-eval "tests/rag_eval/$set.json" 2>&1)
    h8=$(printf '%s\n' "$out" | awk '/hit@8/{print $2}')
    mrr=$(printf '%s\n' "$out" | awk '/MRR/{print $2}')
    if [ -z "$h8" ] || [ -z "$mrr" ]; then
        echo "FAIL $set: no result"; printf '%s\n' "$out" | tail -5; fails=$((fails+1)); continue
    fi
    if awk -v a="$h8" -v b="$h8min" -v c="$mrr" -v d="$mrrmin" 'BEGIN{exit !(a>=b && c>=d)}'; then
        echo "ok   $set  hit@8 $h8 (>= $h8min)  MRR $mrr (>= $mrrmin)"
    else
        echo "FAIL $set  hit@8 $h8 (want >= $h8min)  MRR $mrr (want >= $mrrmin)"
        printf '%s\n' "$out" | grep -A1 MISS
        fails=$((fails+1))
    fi
done <<'EOF'
xibe_code          0.88  0.67
xibe_code_heldout  0.90  0.62
xibe_docs          0.90  0.67
xibe_docs_heldout  0.95  0.82
EOF
exit $fails
