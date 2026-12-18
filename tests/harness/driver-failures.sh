#!/bin/sh
# Status, output preservation and staging cleanup at external-tool boundaries.
set -eu
compiler=${1:-build/euclidc}
work=$(mktemp -d build/driver-failures-XXXXXX)
trap 'rm -rf "$work"' EXIT HUP INT TERM
cp examples/hello.euc "$work/source.euc"
cp "$work/source.euc" "$work/original"
check_failure() {
    expected_status=$1 expected_text=$2
    shift 2
    actual_status=0
    "$compiler" "$@" > "$work/out" 2> "$work/err" || actual_status=$?
    test "$actual_status" = "$expected_status"
    test ! -s "$work/out"
    grep -F "$expected_text" "$work/err" > /dev/null
    test -z "$(find "$work" -name '*.tmp.*' -print)"
}
check_failure 2 'output would overwrite the source file' --emit-c "$work/source.euc" -o "$work/source.euc"
cmp "$work/source.euc" "$work/original"
ln "$work/source.euc" "$work/alias.euc"
check_failure 2 'output would overwrite the source file' --emit-c "$work/source.euc" -o "$work/alias.euc"
cmp "$work/source.euc" "$work/original"
check_failure 2 'cannot create temporary output directory' "$work/source.euc" -o "$work/missing/program"
grep -F "cannot create temporary output directory './$work/missing/program.tmp." "$work/err" > /dev/null
mkdir "$work/directory"
check_failure 2 'cannot install output file' --emit-c "$work/source.euc" -o "$work/directory"
grep -F "cannot install output file '$work/directory':" "$work/err" > /dev/null
test -d "$work/directory"
printf 'previous executable\n' > "$work/program"
cp "$work/program" "$work/previous"
CC=false check_failure 1 'C compiler failed with exit status 1' "$work/source.euc" -o "$work/program"
cmp "$work/program" "$work/previous"
CC="$work/nonexistent-cc" check_failure 1 'cannot execute C compiler' "$work/source.euc" -o "$work/program"
grep -F "cannot execute C compiler '$work/nonexistent-cc':" "$work/err" > /dev/null
cmp "$work/program" "$work/previous"
cat > "$work/signal-cc" <<'EOF'
#!/bin/sh
kill -TERM $$
EOF
chmod +x "$work/signal-cc"
CC="$PWD/$work/signal-cc" check_failure 1 'C compiler terminated by signal' "$work/source.euc" -o "$work/program"
cmp "$work/program" "$work/previous"
CC=true check_failure 2 'cannot install output file' "$work/source.euc" -o "$work/program"
grep -F "cannot install output file '$work/program':" "$work/err" > /dev/null
cmp "$work/program" "$work/previous"

# Quotes and whitespace in paths remain unambiguous and on one line.
mkdir "$work/output 'quoted"
check_failure 2 'cannot install output file' --emit-c "$work/source.euc" -o "$work/output 'quoted"
grep -F "cannot install output file '$work/output '\\''quoted':" "$work/err" > /dev/null
test "$(wc -l < "$work/err")" -eq 1
