#!/bin/sh
# Deliberate failures verify that the runner cannot report false successes.
set -eu
work=$(mktemp -d build/harness-check-XXXXXX)
trap 'rm -rf "$work"' EXIT HUP INT TERM
runner=build/tests/runner
printf 'ok\n' > "$work/expected"
printf 'expected diagnostic\n' > "$work/diagnostic"
check_case() {
    mode=$1 status=$2 expected_out=$3 expected_err=$4 runner_status=$5
    printf 'quick\tharness\tprobe\texec\tbuild/tests/probe\t%s\t%s\t%s\t%s\t-\n' \
        "$mode" "$status" "$expected_out" "$expected_err" > "$work/cases.tsv"
    actual=0
    "$runner" --tier quick --timeout 1 --manifest "$work/cases.tsv" > "$work/log" 2>&1 || actual=$?
    if [ "$actual" -ne "$runner_status" ]; then
        cat "$work/log"
        echo "runner self-test failed: $mode returned $actual, expected $runner_status" >&2
        exit 1
    fi
}
check_case output 0 "$work/expected" - 0
check_case error 1 - "$work/diagnostic" 0
check_case output 0 - - 1
check_case output 1 "$work/expected" - 1
check_case sanitizer 0 - '*' 1
check_case signal 0 - - 1
check_case timeout 0 - - 1
printf 'not a valid case\n' > "$work/cases.tsv"
actual=0
"$runner" --tier quick --manifest "$work/cases.tsv" > "$work/log" 2>&1 || actual=$?
[ "$actual" -eq 2 ] || { cat "$work/log"; exit 1; }
printf '8 runner self-tests, 0 failures\n'
