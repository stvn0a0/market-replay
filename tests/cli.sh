#!/bin/sh
# Integration tests: sh tests/cli.sh ./build/replay
set -eu
export LC_ALL=C

fail() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }
[ "$#" -eq 1 ] || fail "usage: sh tests/cli.sh PATH_TO_REPLAY"
replay=$1
tmp=${TMPDIR:-/tmp}/replay-cli.$$
(umask 077 && mkdir "$tmp") || fail "cannot create $tmp"
trap 'rm -rf "$tmp"' 0
trap 'exit 1' HUP INT TERM

expect() {
    grep -Eq "$1" "$tmp/json" || {
        cat "$tmp/report" >&2
        fail "expected report pattern: $1"
    }
}
run_report() {
    count=$1; shift
    "$replay" run "$@" >"$tmp/report" || fail "run $*"
    tr -d '[:space:]' <"$tmp/report" >"$tmp/json"
    expect '^\{.*\}$'
    if grep -Fq '}{' "$tmp/json"; then fail "expected a single JSON object"; fi
    expect '"events":'"$count"'[,}]'
    expect '"checksum":"[^"]+"'
    expect '"elapsed_ns":[0-9]+[,}]'
    # A few rows can finish within one tick of a coarse clock: no rate to report.
    if ! grep -Fq '"elapsed_ns":0,"events_per_second":null,' "$tmp/json"; then
        expect '"events_per_second":[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?[,}]'
    fi
}
checksum() { sed 's/.*"checksum":"\([^"]*\)".*/\1/' "$tmp/json"; }
histogram() {
    metrics=$(sed -n 's/.*"'"$1"'":{\([^{}]*\)}.*/\1/p' "$tmp/json")
    printf ',%s,\n' "$metrics" | grep -Eq ",\"samples\":$2," ||
        fail "expected $2 samples in $1"
    for key in p50 p95 p99 max; do
        printf ',%s,\n' "$metrics" | grep -Eq ",\"$key\":[0-9]+," ||
            fail "missing integer $key in $1"
    done
}
reject() {
    label=$1; shift
    if "$replay" "$@" >"$tmp/out" 2>"$tmp/err"; then fail "$label accepted"; fi
    [ ! -s "$tmp/out" ] || fail "$label wrote to stdout"
    [ -s "$tmp/err" ] || fail "$label produced no diagnostic"
}

header=seq,ts_ns,symbol,bid_ticks,ask_ticks,bid_size,ask_size
"$replay" generate --events 5 --seed 42 >"$tmp/a.csv"
"$replay" generate --events 5 --seed 42 >"$tmp/b.csv"
"$replay" generate --events 5 --seed 43 >"$tmp/c.csv"
[ "$(head -n 1 "$tmp/a.csv")" = "$header" ] || fail "wrong CSV header"
cmp -s "$tmp/a.csv" "$tmp/b.csv" || fail "same seed gave different CSV"
if cmp -s "$tmp/a.csv" "$tmp/c.csv"; then fail "distinct seeds gave identical CSV"; fi

run_report 5 --input "$tmp/a.csv"
expected=$(checksum)
expect '"mode":"fast"'
expect '"wait":null[,}]'
expect '"service_ns":null[,}]'
expect '"dispatch_lag_ns":null[,}]'
run_report 5 --input - --mode fast --sample-every 2 <"$tmp/a.csv"
[ "$(checksum)" = "$expected" ] || fail "stdin or sampling changed checksum"
histogram service_ns 3
expect '"dispatch_lag_ns":null[,}]'
run_report 5 --input "$tmp/a.csv" --mode paced --speed 10 --sample-every 1
[ "$(checksum)" = "$expected" ] || fail "paced mode changed checksum"
expect '"mode":"paced"'
expect '"wait":"sleep"'
histogram service_ns 5
histogram dispatch_lag_ns 5

run_report 5 --input "$tmp/a.csv" --mode paced --wait hybrid
[ "$(checksum)" = "$expected" ] || fail "hybrid wait changed checksum"
expect '"wait":"hybrid"'
histogram dispatch_lag_ns 5

# A binary capture replays to the same result, from a file or a pipe.
"$replay" convert --input "$tmp/a.csv" --output "$tmp/a.bin" >"$tmp/out" || fail "convert"
[ ! -s "$tmp/out" ] || fail "convert wrote to stdout"
[ "$(wc -c <"$tmp/a.bin" | tr -d ' ')" -eq 184 ] || fail "wrong binary size for 5 events"
run_report 5 --input "$tmp/a.bin"
[ "$(checksum)" = "$expected" ] || fail "binary capture changed checksum"
cat "$tmp/a.bin" | "$replay" run --input - >"$tmp/report" || fail "binary from a pipe"
grep -Fq "$expected" "$tmp/report" || fail "binary pipe changed checksum"
"$replay" convert --input - --output "$tmp/b.bin" <"$tmp/a.csv" || fail "convert from stdin"
cmp -s "$tmp/a.bin" "$tmp/b.bin" || fail "convert is not repeatable"

# Bad input or arguments must never replace a file that is already there.
printf '%s\n' "$header" 1,0,0,2,1,1,1 >"$tmp/bad.csv"
reject "convert of a bad row" convert --input "$tmp/bad.csv" --output "$tmp/b.bin"
cmp -s "$tmp/a.bin" "$tmp/b.bin" || fail "failed convert changed the output file"
cp "$tmp/a.csv" "$tmp/same.csv"
reject "convert onto its input" convert --input "$tmp/same.csv" --output "$tmp/same.csv"
cmp -s "$tmp/a.csv" "$tmp/same.csv" || fail "convert destroyed its input"
reject "convert without output" convert --input "$tmp/a.csv"
reject "convert to a missing folder" convert --input "$tmp/a.csv" --output "$tmp/none/a.bin"
head -c 100 "$tmp/a.bin" >"$tmp/cut.bin"
reject "truncated binary" run --input "$tmp/cut.bin"

# Order book. Both books, every mode and a pipe must give the same result.
"$replay" generate --format itch --events 5000 --seed 42 >"$tmp/a.itch"
"$replay" generate --format itch --events 5000 --seed 42 >"$tmp/b.itch"
cmp -s "$tmp/a.itch" "$tmp/b.itch" || fail "same seed gave different ITCH feeds"
"$replay" generate --format csv --events 5 --seed 42 | cmp -s - "$tmp/a.csv" || fail "csv is not the default format"
book_report() {
    "$replay" book "$@" >"$tmp/report" || fail "book $*"
    tr -d '[:space:]' <"$tmp/report" >"$tmp/json"
    expect '^\{.*\}$'
    expect '"messages":5065[,}]'
    expect '"messages_per_second":[0-9]+([.][0-9]+)?[,}]'
    expect '"peak_live_orders":[1-9][0-9]*[,}]'
    [ -z "${expected_book:-}" ] || [ "$(checksum)" = "$expected_book" ] || fail "book $* changed checksum"
}
book_report --input "$tmp/a.itch"
expected_book=$(checksum)
expect '"mode":"fast"'
expect '"engine":"fast"'
expect '"stocks":64[,}]'
expect '"service_ns":null[,}]'
count_of() { sed 's/.*"'"$1"'":\([0-9]*\).*/\1/' "$tmp/json"; }
[ $(($(count_of executions_first_in_line) + $(count_of executions_at_another_price))) -eq "$(count_of executions)" ] ||
    fail "generated trades take the first order in line"
book_report --input "$tmp/a.itch" --engine simple
expect '"engine":"simple"'
book_report --input - --sample-every 5 <"$tmp/a.itch"
histogram service_ns 1013
book_report --input "$tmp/a.itch" --mode paced --speed 10 --wait hybrid
expect '"wait":"hybrid"'
histogram dispatch_lag_ns 5065
"$replay" book --input "$tmp/a.itch" --symbol SYM07 --depth 3 >"$tmp/out" || fail "depth table"
head -n 1 "$tmp/out" | grep -Eq '^SYM07 at 09:30:00, after 5065 messages$' || fail "depth table title"
[ "$(wc -l <"$tmp/out" | tr -d ' ')" -eq 5 ] || fail "title, header and three levels"
"$replay" book --input "$tmp/a.itch" --until 09:30:00 >"$tmp/report" || fail "until"
grep -Eq '"messages":(6[5-9]|7[0-9]),' "$tmp/report" || fail "until ignored"
"$replay" book --input "$tmp/a.itch" --symbol SYM07 --queue 2 >"$tmp/out" || fail "queue"
[ "$(grep -Ec '^best (bid|ask) [0-9.]+: [0-9]+ orders?, [0-9]+ shares?$' "$tmp/out")" -eq 2 ] || fail "both best prices"
order=$(awk '$1 == 1 { print $4; exit }' "$tmp/out")
"$replay" book --input "$tmp/a.itch" --order "$order" >"$tmp/out" || fail "place of order $order"
grep -Eq "^order $order: bid for [0-9]+ shares? of SYM07 at [0-9.]+$" "$tmp/out" || fail "order description"
grep -Eq '^place 1 of [0-9]+ in line, 0 shares ahead$' "$tmp/out" || fail "place in line"
reject "no such order" book --input "$tmp/a.itch" --order 999999999
reject "queue without symbol" book --input "$tmp/a.itch" --queue 2
reject "queue and depth" book --input "$tmp/a.itch" --symbol SYM07 --queue 2 --depth 2
reject "zero queue" book --input "$tmp/a.itch" --symbol SYM07 --queue 0
reject "order and symbol" book --input "$tmp/a.itch" --symbol SYM07 --order 1
"$replay" generate --format itch --events 200000 --seed 42 >"$tmp/long.itch" || fail "18 seconds of feed"
"$replay" fills --input "$tmp/long.itch" --symbol SYM07 >"$tmp/out" || fail "fill odds"
[ "$(head -n 1 "$tmp/out")" = "SYM07: chance of a fill within 10 s, joining every second from 09:30:01 to 09:30:07" ] ||
    fail "fill odds title"
[ "$(awk 'NR > 2 { samples += $2; rows++ } END { print samples, rows }' "$tmp/out")" = "14 5" ] || fail "fill odds samples"
"$replay" fills --input "$tmp/long.itch" --from 09:30:05 --within 3 >"$tmp/out" || fail "fill odds of all stocks"
[ "$(head -n 1 "$tmp/out")" = "64 stocks: chance of a fill within 3 s, joining every second from 09:30:05 to 09:30:14" ] ||
    fail "fill odds options"
reject "feed too short for fill odds" fills --input "$tmp/a.itch"
reject "fill odds from after the feed" fills --input "$tmp/long.itch" --from 09:40:00
reject "fill odds of an unknown stock" fills --input "$tmp/long.itch" --symbol NOPE
reject "fill odds within no time" fills --input "$tmp/long.itch" --within 0
reject "fill odds with timing" fills --input "$tmp/long.itch" --mode paced
reject "unknown stock" book --input "$tmp/a.itch" --symbol NOPE
reject "until before the feed" book --input "$tmp/a.itch" --until 09:29:59
reject "bad time" book --input "$tmp/a.itch" --until 9:30
reject "unknown engine" book --input "$tmp/a.itch" --engine other
reject "depth without symbol" book --input "$tmp/a.itch" --depth 3
reject "zero depth" book --input "$tmp/a.itch" --symbol SYM07 --depth 0
reject "timing with a table" book --input "$tmp/a.itch" --symbol SYM07 --mode paced
reject "unknown format" generate --format fix --events 5
head -c 9000 "$tmp/a.itch" >"$tmp/cut.itch"
reject "cut-off feed" book --input "$tmp/cut.itch"
reject "CSV as a feed" book --input "$tmp/a.csv"

# Accept equal timestamps and the upper uint32/symbol boundaries.
first=1,7,4095,1,4294967295,4294967295,1
printf '%s\n' "$header" "$first" '2,7,0,1,2,1,1' >"$tmp/ties.csv"
run_report 2 --input "$tmp/ties.csv" --mode paced --speed 10 --sample-every 0
expect '"service_ns":null[,}]'
histogram dispatch_lag_ns 2

# Each malformed row follows a valid row, so late failures must not leak stdout.
while IFS='|' read -r label row; do
    printf '%s\n' "$header" "$first" "$row" >"$tmp/bad.csv"
    reject "$label" run --input "$tmp/bad.csv"
done <<'ROWS'
sequence gap|3,7,0,1,2,1,1
descending time|2,6,0,1,2,1,1
negative time|2,-1,0,1,2,1,1
invalid symbol|2,7,4096,1,2,1,1
crossed quote|2,7,0,2,1,1,1
locked quote|2,7,0,2,2,1,1
zero ticks|2,7,0,0,2,1,1
zero size|2,7,0,1,2,0,1
uint32 overflow|2,7,0,1,4294967296,1,1
missing column|2,7,0,1,2,1
extra column|2,7,0,1,2,1,1,1
ROWS
printf '%s\n' 'wrong,header' "$first" >"$tmp/bad.csv"
reject "bad header" run --input "$tmp/bad.csv"
reject "missing file" run --input "$tmp/missing.csv"
reject "unknown flag" run --input "$tmp/a.csv" --bogus
reject "invalid mode" run --input "$tmp/a.csv" --mode unknown
reject "invalid speed" run --input "$tmp/a.csv" --mode paced --speed 0
reject "invalid wait" run --input "$tmp/a.csv" --mode paced --wait spin
reject "wait in fast mode" run --input "$tmp/a.csv" --wait hybrid
reject "invalid sampling" run --input "$tmp/a.csv" --sample-every -1
reject "invalid event count" generate --events -1 --seed 42
printf '%s\n' "CLI integration checks passed"
