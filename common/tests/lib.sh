# shellcheck shell=bash
# Test helpers, and the tests every monitor must pass (common_tests).
# The canonical copy is in general-monitors/common/tests/lib.sh;
# scripts/sync-common.sh there updates the others.
#
# Everything is written to a new directory under $TMPDIR (/tmp), which is
# left there: handy after a failure, and tiny.

BIN="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
TOOL="$(basename "$BIN")"
PFX="$(echo "$TOOL" | tr '[:lower:]' '[:upper:]')"
TMP="$(mktemp -d -t "$TOOL-test.XXXXXX")"
FIX="$TMP/root"
PIDS=()
PASSED=0
FAILED=0
trap 'kill "${PIDS[@]}" 2>/dev/null' EXIT
export HOME="$TMP/home" LC_ALL=C TZ=UTC
unset XDG_CONFIG_HOME
mkdir -p "$HOME" "$FIX/proc" "$FIX/sys" "$TMP/locale"
# a locale with decimal commas, wherever the test runs
export LOCPATH="$TMP/locale"
localedef -i de_DE -f UTF-8 "$LOCPATH/de_DE.UTF-8" 2>/dev/null || echo "note: no locale data here, skipping the decimal comma tests"

ok()   { PASSED=$((PASSED + 1)); }
bad()  { FAILED=$((FAILED + 1)); echo "FAIL: $*"; }
check() { local name="$1"; shift; if "$@" >/dev/null 2>&1; then ok; else bad "$name"; fi; }   # name cmd...
fails() { local name="$1"; shift; if "$@" >/dev/null 2>&1; then bad "$name"; else ok; fi; }
is()    { if [ "$2" = "$3" ]; then ok; else bad "$1: got '$2', expected '$3'"; fi; }          # name got want
has()   { case "$2" in *"$3"*) ok ;; *) bad "$1: '$3' not in: $2" ;; esac; }                 # name text part
hasnt() { case "$2" in *"$3"*) bad "$1: unexpected '$3' in: $2" ;; *) ok ;; esac; }

# file PATH CONTENT - create a file in the fixture tree
file() { mkdir -p "$FIX$(dirname "$1")"; printf '%s\n' "$2" > "$FIX$1"; }
# link PATH TARGET - create a symlink in the fixture tree
link() { mkdir -p "$FIX$(dirname "$1")"; ln -sfn "$2" "$FIX$1"; }
# the tool, against the fixture tree
fix() { env "${PFX}_SYSROOT=$FIX" "$BIN" "$@"; }
# the same for use with "&", where $! must be the tool and not a shell
bgfix() { exec env "${PFX}_SYSROOT=$FIX" "$BIN" "$@"; }
# json EXPR < json - evaluate a Python expression on the document "d"
json() { python3 -I -c 'import json,sys; d=json.load(sys.stdin); print(eval(sys.argv[1]))' "$1"; }
# wait_for SECONDS cmd...
wait_for() {
    local n=$(($1 * 10)); shift
    while [ "$n" -gt 0 ]; do "$@" >/dev/null 2>&1 && return 0; sleep 0.1; n=$((n - 1)); done
    return 1
}

# common_tests ARGS... - ARGS make the tool raise an alert on the fixture
common_tests() {
    local out log="$TMP/log" pid pid2 day n size loc
    day="$(date +%Y-%m-%d)"

    # interactive display in a real pseudo-terminal; slow, so in the background
    if "$BIN" --help | grep -q "without ncurses"; then
        n=1
        for size in "24 80" "5 20" "60 200"; do
            : > "$TMP/pty$n"
            env "${PFX}_SYSROOT=$FIX" python3 -I tests/pty-test.py "$BIN" "$size" > "$TMP/pty$n" 2>&1 &
            n=$((n + 1))
        done
    fi

    # options
    is "--version" "$("$BIN" --version)" "$TOOL $(cat VERSION)"
    has "--help" "$("$BIN" --help)" "Common options"
    "$BIN" --nonsense >/dev/null 2>&1; is "unknown option" "$?" 2
    "$BIN" --once -i nan >/dev/null 2>&1; is "nan interval" "$?" 2
    "$BIN" --once -i 99999999999d >/dev/null 2>&1; is "huge interval" "$?" 2
    "$BIN" --once -t 1.5 >/dev/null 2>&1; is "fractional count" "$?" 2
    "$BIN" --once -i >/dev/null 2>&1; is "missing value" "$?" 2
    "$BIN" --once --daemon >/dev/null 2>&1; is "two modes" "$?" 2
    "$BIN" --since today --once >/dev/null 2>&1; is "--since without --replay" "$?" 2

    # output formats; comma-decimal locales must not leak into them
    for loc in C C.UTF-8 de_DE.UTF-8; do
        { export LC_ALL=$loc; } 2>/dev/null
        is "json parses ($loc)" "$(fix --once -f json 2>/dev/null | json 'd["host"] != ""')" True
        is "csv columns match ($loc)" "$(fix --once -f csv 2>/dev/null | python3 -I -c '
import csv,sys; r=list(csv.reader(sys.stdin)); print(len(r)==2 and len(r[0])==len(r[1]) and r[0][0]=="ts")')" True
    done
    export LC_ALL=C
    has "alert in --once" "$(fix --once "$@" 2>&1)" "ALERT: "
    is "alert in json" "$(fix --once -f json "$@" | json 'len(d["alerts"]) > 0')" True
    check "real system" "$BIN" --once

    # configuration: file < environment < options; typos don't stop it
    printf '# comment\n%s_FORMAT="json"\nnonsense\n%s_NOPE=1\n%s_TOP=abc\n' "$PFX" "$PFX" "$PFX" > "$TMP/conf"
    out="$(fix -c "$TMP/conf" --once 2>"$TMP/err")"
    is "config file" "$(echo "$out" | json '"ts" in d')" True
    is "config problems reported" "$(grep -c ignoring "$TMP/err")" 3
    has "environment beats config" "$(env "${PFX}_FORMAT=csv" "${PFX}_SYSROOT=$FIX" "$BIN" -c "$TMP/conf" --once 2>/dev/null)" "ts,"
    has "option beats environment" "$(env "${PFX}_FORMAT=csv" "${PFX}_SYSROOT=$FIX" "$BIN" -f text --once 2>/dev/null)" "$TOOL(1)"
    mkdir -p "$TMP/home2/.config/$TOOL"
    echo "${PFX}_FORMAT=csv" > "$TMP/home2/.config/$TOOL/$TOOL.conf"
    has "user config" "$(HOME="$TMP/home2" fix --once)" "ts,"
    fails "missing config file" "$BIN" --once -c "$TMP/nope"
    is "shipped config is clean" "$(fix --once -c "config/$TOOL.conf" 2>&1 >/dev/null)" ""
    sed "s/^#\($PFX\)/\1/" "config/$TOOL.conf" > "$TMP/all"
    is "shipped settings exist" "$(fix --once -c "$TMP/all" 2>&1 >/dev/null)" ""

    # daemon: logs, housekeeping, alert hook, reload
    mkdir -p "$log"
    touch "$log/2001-01-01.log" "$log/notes.txt"
    echo old > "$log/$(date -d '3 days ago' +%Y-%m-%d).log"
    env "${PFX}_SYSROOT=$FIX" "$BIN" --daemon -i 1 -l "$log" -z 2 "$@" \
        --alert-cmd "echo \"\$${PFX}_ALERT_STATE \$${PFX}_ALERT_MESSAGE\" >> $TMP/hook" 2>"$TMP/daemon.err" &
    pid=$!; PIDS+=("$pid")
    check "daemon logs" wait_for 10 test -s "$log/$day.log"
    check "alert hook runs" wait_for 10 grep -q '^raised .' "$TMP/hook"
    check "alert logged" grep -q '^!!! ALERT' "$log/$day.log"
    fails "expired log deleted" test -e "$log/2001-01-01.log"
    check "other files kept" test -e "$log/notes.txt"
    check "old log compressed" test -e "$log/$(date -d '3 days ago' +%Y-%m-%d).log.gz"
    sleep 1.5
    kill -HUP "$pid"
    check "reload" wait_for 10 sh -c "[ \$(grep -c 'logging every' '$TMP/daemon.err') = 2 ]"
    sleep 1.5
    is "alert not repeated after reload" "$(grep -c '^raised' "$TMP/hook")" "$(sort -u "$TMP/hook" | grep -c '^raised')"
    kill -TERM "$pid"; wait "$pid"; is "clean stop" "$?" 0

    # replay
    has "replay" "$("$BIN" --replay -l "$log" --since today)" "====="
    fails "replay of an empty range" "$BIN" --replay -l "$log" --until 2000-01-01
    fails "replay with a bad time" "$BIN" --replay -l "$log" --since sometime
    env "${PFX}_SYSROOT=$FIX" "$BIN" --daemon -i 1 -l "$log" -f json 2>/dev/null & pid=$!
    env "${PFX}_SYSROOT=$FIX" "$BIN" --daemon -i 1 -l "$log" -f csv 2>/dev/null & pid2=$!
    PIDS+=("$pid" "$pid2")
    check "json log" wait_for 10 sh -c "[ \$(wc -l < '$log/$day.jsonl') -ge 2 ]"
    check "csv log" wait_for 10 sh -c "[ \$(wc -l < '$log/$day.csv') -ge 3 ]"
    kill "$pid" "$pid2"; wait "$pid" "$pid2"
    check "json log lines parse" python3 -I -c 'import json,sys; [json.loads(l) for l in open(sys.argv[1])]' "$log/$day.jsonl"

    for size in 1 2 3; do
        [ -f "$TMP/pty$size" ] || continue
        wait_for 30 test -s "$TMP/pty$size"
        is "display, size $size" "$(cat "$TMP/pty$size")" ok
    done
}

finish() {
    echo "$TOOL: $PASSED checks passed, $FAILED failed"
    [ "$FAILED" -eq 0 ]
}
