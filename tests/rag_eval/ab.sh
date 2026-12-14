#!/bin/sh
# A/B the search_code pipeline on the judged eval sets, BM25 only (fast, no
# embedder needed). Usage: sh tests/rag_eval/ab.sh
set -u
cd "$(dirname "$0")/../.."
B=./build/xibe
run() {  # $1 label, rest: env
    label=$1; shift
    for set in xibe_code xibe_code_heldout; do
        r=$(env XIBE_EMBED_BACKEND=disabled XIBE_RAG_PERSIST=0 "$@" $B rag-eval tests/rag_eval/$set.json 2>&1 \
            | awk '/hit@1/{h1=$2} /hit@8/{h8=$2} /MRR/{m=$2} END{printf "h@1 %s  h@8 %s  MRR %s", h1, h8, m}')
        printf "%-28s %-22s %s\n" "$label" "$set" "$r"
    done
}
run "baseline"            XIBE_RAG_CODE_RERANK=0 XIBE_RAG_SPLIT_IDENT=0
run "+split identifiers"  XIBE_RAG_CODE_RERANK=0
run "+rerank (no split)"  XIBE_RAG_SPLIT_IDENT=0
run "+split +rerank"
