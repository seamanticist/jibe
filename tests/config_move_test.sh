#!/bin/sh
# config_move_test.sh — `xibe config move` and `config doctor` end to end,
# against the real binary in a throwaway XIBE_HOME. Storage is configured
# by environment only, so move moves the data and prints the export line.
#   usage: config_move_test.sh <xibe>
set -u
A="$1"
S=$(mktemp -d "${TMPDIR:-/tmp}/xibe_cfgmove_XXXXXX")
# Canonical: on macOS $TMPDIR is under /var -> /private/var, and xibe
# prints the resolved path in its export line.
S=$(cd "$S" && pwd -P)
trap 'rm -rf "$S"' EXIT
# GNU stat says -c, BSD/macOS stat says -f.
mode_of() { stat -c %a "$1" 2>/dev/null || stat -f %Lp "$1"; }
export XIBE_HOME="$S/home"
unset XIBE_THREADS_DIR XIBE_LOGS_DIR XIBE_CACHE_DIR XIBE_STATE_DIR \
      XIBE_CREDENTIALS_DIR XIBE_THREADS_KEEP_DAYS
fails=0
check() { if eval "$2"; then echo "  ok   $1"; else echo "  FAIL $1"; fails=$((fails + 1)); fi; }

mkdir -p "$XIBE_HOME/threads/blobs"
for i in 1 2 3; do printf '{"n":%s}\n' "$i" > "$XIBE_HOME/threads/aaaa00000000000$i.jsonl"; done
printf 'blob' > "$XIBE_HOME/threads/blobs/b1"
printf '{"model_id":"m"}' > "$XIBE_HOME/settings.json"
cp "$XIBE_HOME/settings.json" "$S/settings.before"

echo "move to a new folder"
out=$("$A" config move threads "$S/big/threads"); rc=$?
check "exit 0"                    '[ $rc -eq 0 ]'
check "data arrived"              '[ -f "$S/big/threads/aaaa000000000002.jsonl" ] && [ -f "$S/big/threads/blobs/b1" ]'
check "old copy gone"             '[ ! -e "$XIBE_HOME/threads" ]'
check "prints the export line"    'echo "$out" | grep -q "export XIBE_THREADS_DIR=.$S/big/threads."'
check "settings.json untouched"   'cmp -s "$XIBE_HOME/settings.json" "$S/settings.before"'
check "still 0700"                '[ "$(mode_of "$S/big/threads")" = 700 ]'
check "env var points xibe at it" 'XIBE_THREADS_DIR="$S/big/threads" "$A" config threads | grep -q "$S/big/threads"'

echo "refusals"
mkdir -p "$XIBE_HOME/threads" && echo x > "$XIBE_HOME/threads/new.jsonl"
mkdir -p "$S/full" && touch "$S/full/x"
"$A" config move threads "$S/full" >/dev/null 2>&1; rc=$?
check "non-empty target refused"  '[ $rc -ne 0 ] && [ -f "$XIBE_HOME/threads/new.jsonl" ]'
"$A" config move threads "$XIBE_HOME/threads/inner" >/dev/null 2>&1; rc=$?
check "target inside source"      '[ $rc -ne 0 ]'
"$A" config move bogus "$S/x" >/dev/null 2>&1; rc=$?
check "unknown dir refused"       '[ $rc -eq 2 ]'

if command -v python3 >/dev/null 2>&1; then
    python3 - "$XIBE_HOME/xibe.running.lock" <<'EOF' &
import fcntl, os, sys, time
fd = os.open(sys.argv[1], os.O_RDWR | os.O_CREAT, 0o600)
fcntl.lockf(fd, fcntl.LOCK_SH)
time.sleep(2)
EOF
    sleep 0.5
    "$A" config move threads "$S/t4" >/dev/null 2>&1; rc=$?
    check "refused while xibe runs" '[ $rc -ne 0 ] && [ -f "$XIBE_HOME/threads/new.jsonl" ] && [ ! -e "$S/t4" ]'
    wait
fi

echo "move back"
rm -rf "$XIBE_HOME/threads"
out=$(XIBE_THREADS_DIR="$S/big/threads" "$A" config move threads default); rc=$?
check "exit 0"                    '[ $rc -eq 0 ]'
check "data home again"           '[ -f "$XIBE_HOME/threads/aaaa000000000003.jsonl" ] && [ -f "$XIBE_HOME/threads/blobs/b1" ]'
check "tells you to unset"        'echo "$out" | grep -q "unset XIBE_THREADS_DIR"'

echo "doctor"
chmod 755 "$XIBE_HOME/threads"
"$A" config doctor >/dev/null; rc=$?
check "flags open threads"        '[ $rc -eq 1 ]'
chmod 700 "$XIBE_HOME/threads"
mkdir -p "$XIBE_HOME/credentials" && chmod 700 "$XIBE_HOME/credentials"
"$A" config doctor >/dev/null; rc=$?
check "healthy after fix"         '[ $rc -eq 0 ]'
XIBE_THREADS_KEEP_DAYS=soon "$A" config doctor >/dev/null; rc=$?
check "flags bad KEEP_DAYS"       '[ $rc -eq 1 ]'

[ "$fails" -eq 0 ] && echo "all passed" || echo "$fails failed"
exit "$fails"
