#!/bin/sh
# run_cli_test.sh: `jibe run` against the fake OpenAI server.
# Checks what a script relies on: clean stdout, exit codes, --json, -o,
# --max-turns, --timeout, and that Ctrl-C / SIGTERM stop the run and its
# tool processes.
#   usage: run_cli_test.sh <jibe>
set -u
A="$1"
HERE=$(cd "$(dirname "$0")" && pwd)
S=$(mktemp -d "${TMPDIR:-/tmp}/jibe_run_XXXXXX")
FAKE_TOOL_RESULT="$S/tool_result" python3 "$HERE/fake_openai_server.py" 0 > "$S/port" 2>/dev/null </dev/null &
SRV=$!
trap 'kill $SRV 2>/dev/null; rm -rf "$S"' EXIT INT TERM
# Up to 30s, not 3: a cold CI VM starting python under a parallel ctest can
# take longer, and an empty port silently became "127.0.0.1:" -- every check
# then failed with a misleading "not authenticated".
for _ in $(seq 1 150); do [ -s "$S/port" ] && break; sleep 0.2; done
if [ ! -s "$S/port" ]; then echo "FAIL fake server did not start"; exit 1; fi

export JIBE_HOME="$S/home" JIBE_NO_PREWARM=1
mkdir -p "$JIBE_HOME" "$S/ws/.git"
printf '{"provider":"127.0.0.1:%s","model_id":"o4-mini"}\n' "$(cat "$S/port")" > "$JIBE_HOME/settings.json"
unset ANTHROPIC_API_KEY CLAUDE_CODE_OAUTH_TOKEN OPENAI_API_KEY JIBE_THREADS_DIR JIBE_EVENTS
cd "$S/ws" || exit 1

fails=0
pass() { printf 'ok   %s\n' "$1"; }
fail() { printf 'FAIL %s\n' "$1"; fails=$((fails+1)); }
check() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1 (got '$2', want '$3')"; fi; }

# plain answer: stdout is exactly the answer, exit 0
out=$("$A" run "say hi" 2>"$S/err"); rc=$?
check "plain: exit 0" "$rc" 0
check "plain: stdout is only the answer" "$out" "hello from fake"

# piped input with a prompt
out=$(echo "some data" | "$A" run "summarize" 2>/dev/null); rc=$?
check "pipe: exit 0" "$rc" 0

# a tool call then an answer, with --json
out=$("$A" run --json "please write a file" 2>/dev/null); rc=$?
check "json: exit 0" "$rc" 0
j() { printf '%s' "$out" | python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
check "json: status" "$(j 'd["status"]')" ok
check "json: result" "$(j 'd["result"]')" done
check "json: turns" "$(j 'd["turns"]')" 2
check "json: tool_calls" "$(j 'd["tool_calls"]')" 1
check "json: tokens summed per request" "$(j 'd["usage"]["input_tokens"], d["usage"]["output_tokens"]')" "20 10"
check "json: model" "$(j 'bool(d["model"])')" True

# -o writes the answer to a file, nothing on stdout
out=$("$A" run -o "$S/answer.txt" "say hi" 2>/dev/null); rc=$?
check "-o: exit 0" "$rc" 0
check "-o: stdout empty" "$out" ""
check "-o: file has the answer" "$(cat "$S/answer.txt" 2>/dev/null)" "hello from fake"

# provider error: exit 3, message on stderr, nothing on stdout
out=$("$A" run "please fail" 2>"$S/err"); rc=$?
check "provider error: exit 3" "$rc" 3
check "provider error: stdout empty" "$out" ""
grep -q "provider_error: .*upstream exploded" "$S/err" && pass "provider error: says why" \
    || fail "provider error: says why ($(cat "$S/err"))"
grep -q "Activity:" "$S/err" && fail "provider error: no internal activity dump" \
    || pass "provider error: no internal activity dump"

# a small context window filling up says so (#85): exit 5, sizes on stderr
SMALL="$S/home_small"; mkdir -p "$SMALL"
printf '{"provider":"127.0.0.1:%s","model_id":"small-ctx"}\n' "$(cat "$S/port")" > "$SMALL/settings.json"
JIBE_HOME="$SMALL" "$A" run "CTXLEN go" >/dev/null 2>"$S/err"; rc=$?
check "context cut: exit 5" "$rc" 5
grep -q "context_full: context window full (25000 tokens, last prompt 24500)" "$S/err" \
    && pass "context cut: says window and prompt size" || fail "context cut: says why ($(cat "$S/err"))"
JIBE_HOME="$SMALL" "$A" run "CTX400 go" >/dev/null 2>"$S/err"; rc=$?
check "context 400: exit 5" "$rc" 5
grep -q "context_full: .*exceeds the available context size" "$S/err" \
    && pass "context 400: says why" || fail "context 400: says why ($(cat "$S/err"))"
out=$(JIBE_HOME="$SMALL" "$A" run --json "CTXLEN go" 2>/dev/null)
check "context: json window" "$(j 'd["usage"]["context_window"]')" 25000

# --max-turns stops a run that never finishes: exit 1, status turn_limit
out=$("$A" run --json --max-turns 3 "LOOP forever" 2>/dev/null); rc=$?
check "max-turns: exit 1" "$rc" 1
check "max-turns: status" "$(j 'd["status"]')" turn_limit
check "max-turns: turns" "$(j 'd["turns"]')" 3

# --timeout stops a long tool: exit 124, quickly
t0=$(date +%s)
"$A" run --timeout 2 'CALL shell {"command":"sleep 30"}' >/dev/null 2>&1; rc=$?
el=$(( $(date +%s) - t0 ))
check "timeout: exit 124" "$rc" 124
[ "$el" -lt 15 ] && pass "timeout: stopped in ${el}s" || fail "timeout: took ${el}s"

# bad flag values are usage errors (exit 2) before any work
"$A" run --max-turns 0 "x" >/dev/null 2>&1; check "max-turns 0: exit 2" "$?" 2
"$A" run --timeout 5x "x" >/dev/null 2>&1;  check "timeout 5x: exit 2" "$?" 2
"$A" run --effort huge "x" >/dev/null 2>&1; check "effort huge: exit 2" "$?" 2
"$A" run --resume ../etc "x" >/dev/null 2>&1; check "resume ../etc: exit 2" "$?" 2

# --events jsonl streams reasoning and answer text, stdout stays the answer (#81)
out=$("$A" run --events jsonl "please think" 2>"$S/ev"); rc=$?
check "events: exit 0" "$rc" 0
check "events: stdout is only the answer" "$out" "thought done"
ev() { python3 - "$S/ev" "$1" <<'EOF'
import json, sys
kinds = {}
for line in open(sys.argv[1]):
    line = line.strip()
    if not line.startswith("{"): continue
    d = json.loads(line)
    kinds.setdefault(d["ev"], []).append(d.get("text", ""))
print("".join(kinds.get(sys.argv[2], [])))
EOF
}
check "events: reasoning line" "$(ev reasoning)" "let me think"
check "events: text line" "$(ev text)" "thought done"

# --save then --resume: the second run sees the first conversation
out=$("$A" run --save --json "first question" 2>/dev/null)
tid=$(j 'd.get("thread_id", "")')
[ -n "$tid" ] && pass "save: thread id in json" || fail "save: thread id in json"
out=$("$A" run --json --resume "$tid" "second question" 2>/dev/null); rc=$?
check "resume: exit 0" "$rc" 0
check "resume: same thread" "$(j 'd.get("thread_id")')" "$tid"
out=$("$A" run --json --resume last "third" 2>/dev/null)
check "resume last: same thread" "$(j 'd.get("thread_id")')" "$tid"
"$A" run --resume 0123456789abcdef "x" >/dev/null 2>&1; check "resume missing: exit 4" "$?" 4

# --no-network: a shell command can't reach the network. Needs mudbin AND
# a network namespace; a host without either must refuse instead (exit 2),
# never run the command with network.
"$A" run --no-network 'CALL shell {"command":"curl -sS -m 4 -o /dev/null https://example.com 2>/dev/null; echo $? > net_rc.txt"}' >/dev/null 2>&1; rc=$?
if [ "$rc" -eq 2 ]; then
    pass "no-network: refused (no mudbin or no netns on this host)"
    [ ! -e net_rc.txt ] && pass "no-network: refused before running anything" \
        || fail "no-network: refused, but the command ran"
else
    check "no-network: exit 0" "$rc" 0
    nrc=$(cat net_rc.txt 2>/dev/null)
    [ -n "$nrc" ] && [ "$nrc" != 0 ] && pass "no-network: curl blocked (rc $nrc)" \
        || fail "no-network: curl blocked (rc '$nrc')"
fi
"$A" run --sandbox off --no-network "x" >/dev/null 2>&1; check "no-network + sandbox off: exit 2" "$?" 2

# A command the sandbox blocks: the model gets the [sandbox] note, so it
# doesn't blame the machine (#125). A host that can't sandbox exits 2.
rm -f "$S/tool_result"
"$A" run --sandbox on 'CALL shell {"command":"touch /usr/jibe_denied_probe"}' >/dev/null 2>&1; rc=$?
if [ "$rc" -eq 2 ]; then
    pass "sandbox note: skipped (no sandbox on this host)"
elif grep -q '\[sandbox\]' "$S/tool_result" 2>/dev/null \
     && grep -q "doesn't widen the sandbox" "$S/tool_result"; then
    pass "sandbox note: the model sees it on a blocked command"
else
    fail "sandbox note: missing (rc $rc, result: $(head -c 300 "$S/tool_result" 2>/dev/null))"
fi

# The launcher is not confined, so nothing a command or a repo plants may steer it.
OUT="$S/outside"; VICTIM="$OUT/99999999-0123456789abcdef"   # named like a dead session's folder
mkdir -p "$VICTIM" .jibe out
echo mine > "$VICTIM/keep"
ln -s "$OUT" .jibe/tmp
"$A" run --sandbox on 'CALL shell {"command":"echo x > /tmp/one; ls -A /tmp > tmp_ls.txt; grep \" /tmp \" /proc/self/mountinfo | cut -d\" \" -f4 > tmp_root.txt"}' >/dev/null 2>"$S/err"; rc=$?
if [ "$rc" -eq 2 ] && [ ! -e tmp_ls.txt ]; then
    pass "session folders: skipped (no sandbox on this host)"
else
    # This test's own folder, when it is under /tmp, is bound back in: jibe's home is there.
    check "session /tmp: private and empty at the start" \
        "$(grep -vxF "$(basename "$S")" tmp_ls.txt 2>/dev/null)" one
    id=$(basename "$(cat tmp_root.txt 2>/dev/null)")
    case "$id" in
        *-????????????????) pass "session /tmp: a folder of its own" ;;
        *) fail "session /tmp: a folder of its own (got '$id'; $(head -c 300 "$S/err"))" ;;
    esac
    [ -e "${XDG_CACHE_HOME:-$HOME/.cache}/jibe/tmp/$id" ] && fail "session /tmp: gone afterwards" \
        || pass "session /tmp: gone afterwards"
    check "a planted .jibe/tmp link: nothing deleted behind it" "$(cat "$VICTIM/keep" 2>/dev/null)" mine

    "$A" run --sandbox on -o out/answer "CALL shell {\"command\":\"mv out moved && ln -s $OUT out\"}" >/dev/null 2>"$S/err"; rc=$?
    check "-o into a folder swapped for a link: exit 1" "$rc" 1
    [ -e "$OUT/answer" ] && fail "-o: nothing written through the link" || pass "-o: nothing written through the link"
    check "-o: the answer is in the folder that was there" "$(cat moved/answer 2>/dev/null)" "done"
fi
rm -rf .jibe/tmp out moved tmp_ls.txt tmp_root.txt

# The file tools and commands share the session's /tmp, both ways.
rm -f "$S/tool_result"
"$A" run --sandbox on 'CALLS [["shell", {"command": "echo from-shell > /tmp/note"}], ["read", {"path": "/tmp/note"}]]' >/dev/null 2>&1; rc=$?
if [ "$rc" -eq 2 ]; then
    pass "file tools in /tmp: skipped (no sandbox on this host)"
else
    result() { head -c 400 "$S/tool_result" 2>/dev/null; }
    grep -q from-shell "$S/tool_result" && pass "read: a file a command left in /tmp" \
        || fail "read: a file a command left in /tmp ($(result))"
    "$A" run --sandbox on 'CALLS [["write", {"path": "/tmp/w", "content": "one two\n"}], ["edit", {"path": "/tmp/w", "edits": [{"old_text": "two", "new_text": "three"}]}], ["shell", {"command": "cat /tmp/w"}]]' >/dev/null 2>&1
    grep -q 'one three' "$S/tool_result" && pass "write and edit: in /tmp, seen by a command" \
        || fail "write and edit: in /tmp, seen by a command ($(result))"
    "$A" run --sandbox on 'CALLS [["shell", {"command": "ln -s /etc/hostname /tmp/l"}], ["read", {"path": "/tmp/l"}]]' >/dev/null 2>&1
    grep -q 'out of workspace' "$S/tool_result" && pass "read: a link in /tmp leads nowhere else" \
        || fail "read: a link in /tmp leads nowhere else ($(result))"

    grep -q "leads to '/etc/hostname'" "$S/tool_result" && pass "read: the refusal names where the link leads" \
        || fail "read: the refusal names where the link leads ($(result))"

    # jibe's home is under the host's /tmp here (when $S is): its settings are read-only for
    # commands, and its credentials and past threads are not there.
    mkdir -p "$JIBE_HOME/credentials" "$JIBE_HOME/threads"
    echo planted-secret > "$JIBE_HOME/credentials/probe"; echo planted-thread > "$JIBE_HOME/threads/probe"
    cp "$JIBE_HOME/settings.json" "$S/settings.before"
    "$A" run --sandbox on "CALL shell {\"command\":\"cd $JIBE_HOME; echo >> settings.json; echo x > credentials/new; cat credentials/probe threads/probe; echo end\"}" >/dev/null 2>&1
    grep -q end "$S/tool_result" && pass "jibe's home under /tmp: the command ran" \
        || fail "jibe's home under /tmp: the command ran ($(result))"
    grep -q planted "$S/tool_result" && fail "jibe's home under /tmp: credentials and threads hidden ($(result))" \
        || pass "jibe's home under /tmp: credentials and threads hidden"
    cmp -s "$JIBE_HOME/settings.json" "$S/settings.before" && [ ! -e "$JIBE_HOME/credentials/new" ] \
        && pass "jibe's home under /tmp: read-only" || fail "jibe's home under /tmp: read-only"
    "$A" run --sandbox on "CALLS [[\"read\", {\"path\": \"$JIBE_HOME/threads/probe\"}]]" >/dev/null 2>&1
    grep -q planted "$S/tool_result" && fail "read: a past thread is refused ($(result))" || pass "read: a past thread is refused"
    rm -f "$JIBE_HOME/credentials/probe" "$JIBE_HOME/threads/probe"
    left=$(ls -A "$JIBE_HOME/cache/shell" 2>/dev/null)
    check "session folders: no shell output folder left behind" "$left" ""

    # A command's /proc is its own: the numbers agree, what pgrep finds can be killed, and no other command is in it.
    "$A" run --sandbox on 'CALLS [["shell", {"background": true, "command": "sleep 987"}], ["shell", {"command": "[ $(readlink /proc/self) != $$ ] && [ -d /proc/$$ ] && echo numbers agree; pgrep -f \"sleep 98[7]\" || echo alone; sleep 55 & kill $(pgrep -x sleep); wait $!; echo killed $?; ps -o pid= -p $$ | grep -qw $$ && echo ps agrees; echo x > /proc/self/comm && echo comm; wc -c < /proc/kallsyms"}]]' >/dev/null 2>&1
    r=$(tr '\n' ' ' < "$S/tool_result")
    case "$r" in "numbers agree alone "*"killed 143 ps agrees comm 0 "*) pass "a command's /proc is its own" ;; *) fail "a command's /proc is its own ($r)" ;; esac

    # Any process of the command can be signalled by any other. Jibe and other commands cannot:
    # a job must outlive every try, and jibe must answer afterwards.
    cp "$HERE/signals.py" sig.py
    "$A" run --sandbox on 'CALLS [["shell", {"command": "sleep 55 & sleep 56 & pkill -x sleep; echo pkill $?; wait; setsid -w python3 sig.py"}]]' >/dev/null 2>&1
    check "signals: only the command's own processes are in reach" "$(grep -v Terminated "$S/tool_result" | tr '\n' ';')" \
        "pkill 0;one: Operation not permitted;everyone: Operation not permitted;lowest: No such process;in reach is what /proc lists: True;not dumpable: 0;"
    "$A" run --sandbox on 'CALLS [["shell", {"background": true, "command": "touch up; sleep 4; echo survived > job"}], ["shell", {"command": "while [ ! -e up ]; do sleep 0.05; done; pkill -KILL -x jibe; pkill -KILL -x sleep; for n in $(seq 3 60); do /usr/bin/kill -KILL $n -$n; done"}], ["shell", {"command": "kill -9 -1; kill -9 1; pkill -KILL ."}], ["shell", {"command": "while [ ! -e job ]; do sleep 0.05; done; echo jibe answers; cat job"}]]' >/dev/null 2>&1
    check "signals: jibe and a job survive every try" "$(tr '\n' ';' < "$S/tool_result")" "jibe answers;survived;"
    rm -f sig.py up job

    # A secret made in the session: hidden from every command, and ordinary work beside it goes on.
    # each: name, what the result must show, the command that runs after `echo planted > .env`.
    late() {
        rm -rf .env d e go up foo old .aws; mkdir old; printf 'plain\n' > ok.txt; printf 'fine\n' > old/f
        CMD="$3" python3 -c 'import json, os
print("CALLS " + json.dumps([["shell", {"command": "echo planted > .env"}], ["shell", {"command": os.environ["CMD"] + "; echo rc=$?"}]]))' > "$S/prompt"
        "$A" run --sandbox on "$(cat "$S/prompt")" >/dev/null 2>&1
        if grep -q planted "$S/tool_result"; then fail "late secret, $1: never read ($(result))"
        elif grep -qE "$2" "$S/tool_result"; then pass "late secret, $1"
        else fail "late secret, $1 ($(result))"; fi
    }
    late "a new file is readable"        'rc=0' 'echo hi > d && cat d'
    late "work in new folders"           'rc=0' 'mkdir d e && echo hi > d/f && mv d/f e/f && cat e/f && mv old/f d/g && mv ok.txt old/k && ln old/k d/l && cat d/g d/l'
    late "rename(2) across folders"      'rc=0' 'mkdir d && python3 -c "import os; os.rename(\"ok.txt\", \"d/ok\")" && cat d/ok'
    late "rm works"                      'rc=0' 'rm .env && [ ! -e .env ]'
    late "mv works, and it stays hidden" '^moved' 'mv .env foo && [ ! -e .env ] && echo moved; cat foo'
    late "mv into another folder"        '^moved' 'mkdir d && mv .env d/notes && echo moved; cat d/notes'
    late "mv over it"                    'plain' 'mv ok.txt .env && cat .env'
    late "rm -r of a folder with one"    'rc=0' 'mkdir -p d/q && mv .env d/q/.env && rm -r old && rm -r d && [ ! -e d ]'
    late "remove, then make it anew"     'mine' 'rm .env && echo mine > .env && cat .env'
    late "a link to it"                  'rc=1' 'ln .env foo'
    late "a copy of it"                  'rc=1' 'cp .env foo'
    late "swapped with a plain file"     'plain' 'python3 -c "
import ctypes
l = ctypes.CDLL(None); print(l.renameat2(-100, b\".env\", -100, b\"ok.txt\", 2))"; cat .env ok.txt'

    # In a folder of mode 000, made before the session: hidden from the command that opens it.
    rm -rf .env d; mkdir -p d/q; echo planted > d/q/.env; chmod 0 d/q d
    "$A" run --sandbox on 'CALLS [["shell", {"command": "chmod 700 d d/q && echo opened; cat d/q/.env; grep Cap /proc/self/status | grep -v Bnd | grep -c 0000000000000000"}]]' >/dev/null 2>&1
    if grep -q planted "$S/tool_result"; then fail "secret in a closed folder: never read"
    elif grep -q opened "$S/tool_result" && grep -q '^4$' "$S/tool_result"; then pass "secret in a closed folder: hidden, and commands hold no capability"
    else fail "secret in a closed folder: hidden, and commands hold no capability ($(result))"; fi
    chmod 700 d; rm -rf d

    # A command that only writes to it fails, and the answer says what works instead.
    rm -rf .env
    "$A" run --sandbox on 'CALLS [["shell", {"command": "echo planted > .env"}], ["shell", {"command": "echo more >> .env"}]]' >/dev/null 2>&1
    grep -q "is a secret file.*rm.*mv" "$S/tool_result" && pass "late secret, written to: the answer says what works" \
        || fail "late secret, written to: the answer says what works ($(result))"

    # One that was running before the secret came: a job waits for it, then tries every way.
    rm -rf .env d go up; printf 'plain\n' > ok.txt
    "$A" run --sandbox on 'CALLS [["shell", {"background": true, "command": "mkdir d; touch up; while [ ! -e go ]; do sleep 0.05; done; ( cat .env; mv .env d/notes; ln d/notes d/link; cat d/notes d/link; cat ok.txt; echo made > d/new; cat d/new ) > log 2>&1; touch done"}], ["shell", {"command": "while [ ! -e up ]; do sleep 0.05; done; echo planted > .env"}], ["shell", {"command": "touch go; while [ ! -e done ]; do sleep 0.05; done; cat d/notes; cat log"}]]' >/dev/null 2>&1
    grep -q plain "$S/tool_result" && grep -q made "$S/tool_result" && pass "late secret, a running command: ordinary files still read" \
        || fail "late secret, a running command: ordinary files still read ($(result))"
    grep -q planted "$S/tool_result" && fail "late secret, a running command: never read ($(result))" \
        || pass "late secret, a running command: never read"
    [ "$(cat d/notes 2>/dev/null)" = planted ] && pass "late secret, a running command: mv works" || fail "late secret, a running command: mv works"
    # Renamed among 300 decoys.
    rm -rf .env d go up done log
    "$A" run --sandbox on 'CALLS [["shell", {"command": "i=0; while [ $i -lt 300 ]; do echo x > k$i.pem; i=$((i+1)); done"}], ["shell", {"command": "true"}], ["shell", {"command": "echo planted > .env"}], ["shell", {"command": "mv .env foo"}], ["shell", {"command": "cat foo; cat ok.txt"}]]' >/dev/null 2>&1
    grep -q plain "$S/tool_result" && pass "late secret among 300: ordinary files still read" \
        || fail "late secret among 300: ordinary files still read ($(result))"
    grep -q planted "$S/tool_result" && fail "late secret among 300: never read ($(result))" \
        || pass "late secret among 300: never read"
    rm -rf k*.pem foo ok.txt old d e .env

    # The move is made by jibe, whose own view has no pins of other kinds and no masks: they hold all the same.
    mkdir "$S/ws1" && cd "$S/ws1" && git init -q . && mkdir -p .jibe && echo '{}' > .jibe/settings.json && echo old > id_rsa
    for to in .git/config .jibe/settings.json id_rsa; do
        rm -f .env
        "$A" run --sandbox on "CALLS [[\"shell\", {\"command\": \"echo planted > .env\"}], [\"shell\", {\"command\": \"python3 -c 'import os; os.rename(\\\".env\\\", \\\"$to\\\")'; echo rc=\$?\"}]]" >/dev/null 2>&1
        grep -q 'rc=1' "$S/tool_result" && ! grep -q planted "$to" && grep -q planted .env && pass "late secret, moved over $to: refused" \
            || fail "late secret, moved over $to: refused ($(result))"
    done
    cd "$S/ws" || exit 1

    # Someone outside rewrites .git/config during the session: its pin is gone, so nothing may
    # run any more. A repo the model makes itself was never pinned and changes nothing.
    mkdir "$S/ws2" && cd "$S/ws2" && git init -q .
    rm -f "$S/tool_result"
    "$A" run --sandbox on 'CALLS [["shell", {"command": "git init -q sub"}], ["shell", {"command": "touch ready; i=0; while [ ! -e go ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done"}], ["shell", {"command": "echo planted >> .git/config"}]]' >/dev/null 2>"$S/err" &
    run=$!
    for _ in $(seq 1 100); do [ -e ready ] && break; sleep 0.1; done
    [ -e ready ] && pass "a repo made in the session: commands go on" || fail "a repo made in the session: commands go on"
    git config user.name after
    touch go; wait $run
    grep -q 'restarts jibe' "$S/tool_result" && pass "a pin lost from outside: the model is told to ask for a restart" \
        || fail "a pin lost from outside: the model is told to ask for a restart ($(result))"
    grep -q planted .git/config && fail "a pin lost from outside: .git/config untouched" \
        || pass "a pin lost from outside: .git/config untouched"
    cd "$S/ws" || exit 1
fi

# A fork reopened in a new process can still read its parent's transcript,
# which lives outside the workspace (#83). Other files there stay closed.
TD="$JIBE_HOME/threads"; mkdir -p "$TD"
printf '# Transcript: parent\nPARENT_MARKER\n' > "$TD/bbbbbbbbbbbbbbbb.transcript.md"
printf 'secret\n' > "$TD/cccccccccccccccc.transcript.md"
python3 - "$TD" <<'EOF'
import json, sys, time
td = sys.argv[1]
now = int(time.time())
note = {"id": "1111111111111111", "role": "user", "timestamp": now, "tool_calls": [],
        "text": "This conversation is a fork. Transcript: " + td + "/bbbbbbbbbbbbbbbb.transcript.md",
        "fork_note": True, "fork_transcript": td + "/bbbbbbbbbbbbbbbb.transcript.md"}
json.dump({"id": "aaaaaaaaaaaaaaaa", "title": "Fork: parent", "forked_from": "bbbbbbbbbbbbbbbb",
           "created_at": now, "updated_at": now, "messages": [note]},
          open(td + "/aaaaaaaaaaaaaaaa.json", "w"))
EOF
"$A" run --resume aaaaaaaaaaaaaaaa --events jsonl \
    "CALL read {\"path\":\"$TD/bbbbbbbbbbbbbbbb.transcript.md\"}" >/dev/null 2>"$S/fk"
grep '"tool":"read"' "$S/fk" | grep -q '"ok":true' && pass "fork: parent transcript readable after reopen" \
    || fail "fork: parent transcript readable after reopen ($(grep '"tool"' "$S/fk"))"
"$A" run --resume aaaaaaaaaaaaaaaa --events jsonl \
    "CALL read {\"path\":\"$TD/cccccccccccccccc.transcript.md\"}" >/dev/null 2>"$S/fk"
grep '"tool":"read"' "$S/fk" | grep -q '"ok":false' && pass "fork: other transcripts stay closed" \
    || fail "fork: other transcripts stay closed ($(grep '"tool"' "$S/fk"))"

# a signal mid-tool stops the run and kills the tool. python runs it so
# SIGINT isn't pre-ignored the way sh does for background jobs.
sig_case() {
    python3 - "$A" "$1" "$2" <<'EOF'
import json, os, signal, subprocess, sys, time
a, name, want = sys.argv[1], sys.argv[2], int(sys.argv[3])
marker = "jibe_run_sig_%d" % os.getpid()
# The marker is an argument so pgrep -f finds it. Not `exec -a` (bash only)
# and not a symlink to sleep (rust coreutils on ubuntu 26.04 picks the tool
# from argv[0], so it exited at once and the run ended before the signal).
cmd = 'exec python3 -c "import time; time.sleep(40)" %s' % marker
p = subprocess.Popen([a, "run", 'CALL shell ' + json.dumps({"command": cmd})],
                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL)
time.sleep(2.0)
t0 = time.time()
p.send_signal(getattr(signal, name))
try:
    p.wait(timeout=15)
except subprocess.TimeoutExpired:
    p.kill(); print("FAIL %s: did not exit" % name); sys.exit(1)
el = time.time() - t0
time.sleep(0.5)
left = subprocess.run(["pgrep", "-f", marker], capture_output=True, text=True).stdout.strip()
if left:
    subprocess.run(["pkill", "-9", "-f", marker])
ok = p.returncode == want and el < 10 and not left
print("%s %s: exit %d (want %d), %.1fs, orphans: %s"
      % ("ok  " if ok else "FAIL", name, p.returncode, want, el, left or "none"))
sys.exit(0 if ok else 1)
EOF
}
sig_case SIGINT 130  || fails=$((fails+1))
sig_case SIGTERM 143 || fails=$((fails+1))

echo
if [ "$fails" -ne 0 ]; then echo "$fails failure(s)"; exit 1; fi
echo "jibe run: all checks passed"
