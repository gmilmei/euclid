#!/bin/sh
# Check progress independently of random staging paths and diagnostic wording.
set -eu
compiler=${1:-build/euclidc}
work=$(mktemp -d build/verbosity-XXXXXX)
trap 'rm -rf "$work"' EXIT HUP INT TERM

"$compiler" --check-syntax examples/hello.euc > "$work/out" 2> "$work/err"
test ! -s "$work/out"
test ! -s "$work/err"
"$compiler" -v --check-syntax examples/hello.euc > "$work/out" 2> "$work/err"
cat > "$work/expected" <<'EOF'
euclidc: Reading source
euclidc: Tokenizing source
euclidc: Checking syntax
euclidc: Checks completed
EOF
cmp "$work/expected" "$work/err"
test ! -s "$work/out"
"$compiler" -vv --check-syntax examples/hello.euc > "$work/out" 2> "$work/detailed"
grep -F 'euclidc: Source: examples/hello.euc (' "$work/detailed" > /dev/null
"$compiler" -v -v --check-syntax examples/hello.euc > "$work/out" 2> "$work/repeated"
cmp "$work/detailed" "$work/repeated"
"$compiler" -vv -v --check-syntax examples/hello.euc > "$work/out" 2> "$work/repeated"
cmp "$work/detailed" "$work/repeated"

"$compiler" -v --emit-c examples/hello.euc -o "$work/quiet.c" > "$work/out" 2> "$work/err"
cat > "$work/expected" <<'EOF'
euclidc: Loading and parsing sources
euclidc: Checking semantics
euclidc: Generating C
euclidc: Compilation completed
EOF
cmp "$work/expected" "$work/err"
test ! -s "$work/out"
"$compiler" -vv --emit-c examples/hello.euc -o "$work/detailed.c" > "$work/out" 2> "$work/err"
cmp "$work/quiet.c" "$work/detailed.c"
grep -F 'euclidc: Checking expression types' "$work/err" > /dev/null
if grep -F 'C command:' "$work/err"; then exit 1; fi

"$compiler" -vv -I examples/modules examples/modules/application.euc -o "$work/modules" > "$work/out" 2> "$work/err"
grep -F '/examples/modules/counter.euc (' "$work/err" > /dev/null
"$work/modules" > "$work/result"
cmp tests/cases/examples/modules-application.stdout "$work/result"

"$compiler" -vv -O --enable-real examples/real.euc -o "$work/program'quoted" > "$work/out" 2> "$work/err"
test ! -s "$work/out"
grep -F 'euclidc: C command:' "$work/err" > /dev/null
grep -F "'-O2'" "$work/err" > /dev/null
grep -F "'-lm'" "$work/err" > /dev/null
grep -F "'\\''" "$work/err" > /dev/null
"$work/program'quoted" > "$work/result"
cmp tests/cases/examples/real.stdout "$work/result"

"$compiler" --list-legality examples/hello.euc > "$work/report" 2> "$work/err"
"$compiler" -vv --list-legality examples/hello.euc > "$work/verbose-report" 2> "$work/err"
cmp "$work/report" "$work/verbose-report"
grep -F 'euclidc: Writing legality report' "$work/err" > /dev/null

status=0
CC=false "$compiler" -vv examples/hello.euc -o "$work/failed" > "$work/out" 2> "$work/err" || status=$?
test "$status" = 1
test ! -e "$work/failed"
grep -F 'euclidc: Compiling and linking C' "$work/err" > /dev/null
if grep -F 'Compilation completed' "$work/err"; then exit 1; fi

printf 'type Broken = module initially begin @ end start end Broken\n' > "$work/broken.euc"
status=0
"$compiler" -vv "$work/broken.euc" -o "$work/failed" > "$work/out" 2> "$work/err" || status=$?
test "$status" = 1
if grep -E 'Checking semantics|Generating C|Compilation completed' "$work/err"; then exit 1; fi
