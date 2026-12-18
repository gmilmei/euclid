#!/bin/sh
set -eu
compiler=${1:-build/euclidc}
command -v jq > /dev/null || { echo 'JSON consumer tests require jq' >&2; exit 2; }
work=$(mktemp -d build/json-consumer-XXXXXX)
trap 'rm -rf "$work"' EXIT HUP INT TERM
source_file="$work/source \"é.euc"
cp tests/cgen/scalar-ranges.euc "$source_file"
"$compiler" --list-legality "$source_file" > "$work/report" 2> "$work/err"
test ! -s "$work/err"
jq -e -f tests/harness/legality-report.jq "$work/report" > /dev/null
# Compare the exported bytes against the input independently of the compiler.
source_hex=$(od -An -v -tx1 "$source_file" | tr -d ' \n')
source_path=$(realpath "$source_file")
path_hex=$(printf '%s' "$source_path" | od -An -v -tx1 | tr -d ' \n')
jq -e --arg content "$source_hex" --arg file "$path_hex" '
  (.sources | length == 1) and
  .sources[0].content_bytes.data == $content and .sources[0].path_bytes.data == $file and
  (.checks | length > 0) and any(.checks[]; .rule == "D03") and
  any(.checks[]; .local_guard != null and .local_guard != "e0")
' "$work/report" > /dev/null
# Negative controls ensure the independent consumer rejects broken contracts.
for mutation in '.complete = true' '.checks[0].condition = "missing"' \
    '.expressions += [.expressions[0]]' '.sources[0].content_bytes.data = "xx"'; do
    jq "$mutation" "$work/report" > "$work/broken"
    if jq -e -f tests/harness/legality-report.jq "$work/broken" > /dev/null 2>&1; then
        echo "JSON consumer accepted invalid report: $mutation" >&2
        exit 1
    fi
done
"$compiler" --list-legality -I examples/modules examples/modules/application.euc > "$work/includes" 2> "$work/err"
test ! -s "$work/err"
jq -e -f tests/harness/legality-report.jq "$work/includes" > /dev/null
jq -e '.sources | length == 2' "$work/includes" > /dev/null
