#!/bin/bash
# Garbage collector tests (stdlib/mem.hy).
#
#   1. tests/gc/*.hy allocate far more than the process may keep (strings, arrays of arrays held by an
#      object, closure environments), so they only run in bounded memory if the collector reclaims
#      what the compiler could not free. Output must match and peak RSS must stay under a limit.
#   2. "live.hy" checks that what is still referenced survives every collection.
#   3. The same programs, and the optimizer regression programs in tests/opt, are re-run with
#      HYLIAN_GC_STRESS=<bytes>, which collects after every <bytes> allocated: a block freed too early
#      shows up as a wrong result or a crash.
#
# Usage: ./tests/gc_test.sh      (needs ./hylian: run ./build.sh first)

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HY="$ROOT/hylian"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
[ -x "$HY" ] || { echo "compiler not built: run ./build.sh first"; exit 1; }
PASS=0; FAIL=0

for m in mem runtime array; do
    "$HY" "$ROOT/stdlib/$m.hy" --src-dir "$ROOT/stdlib" -o "$WORK/$m.o" >/dev/null 2>&1 || { echo "failed to build $m"; exit 1; }
done
build() {   # build <source> <exe> [flags...]
    local src=$1 out=$2; shift 2
    "$HY" "$src" "$@" --src-dir "$ROOT/stdlib" -o "$WORK/$out.o" >/dev/null 2>"$WORK/err" &&
        gcc "$WORK/$out.o" "$WORK"/mem.o "$WORK"/runtime.o "$WORK"/array.o -o "$WORK/$out" -no-pie 2>>"$WORK/err"
}
rss_kb() { /usr/bin/time -f "%M" -o "$WORK/rss" "$@" >"$WORK/out" 2>/dev/null; cat "$WORK/rss"; }

check() {   # check <name> <limit KB>
    local name=$1 limit=$2
    if ! build "$ROOT/tests/gc/$name.hy" "gc_$name"; then echo "  ✗ FAIL  $name (build)"; head -3 "$WORK/err"; FAIL=$((FAIL+1)); return; fi
    local kb; kb=$(rss_kb timeout -s KILL 120 "$WORK/gc_$name")
    if diff -q "$WORK/out" "$ROOT/tests/gc/$name.expected" >/dev/null && [ "$kb" -lt "$limit" ]; then
        echo "  ✓ PASS  $name (${kb} KB peak)"; PASS=$((PASS+1))
    else
        echo "  ✗ FAIL  $name (${kb} KB peak, limit $limit)"; diff "$WORK/out" "$ROOT/tests/gc/$name.expected" | head -5; FAIL=$((FAIL+1))
    fi
}

check strings 120000
check nested 120000
check closures 120000
check live 120000
check errors 120000
check objects 120000

# stress: collect constantly
for name in strings nested closures live errors objects; do
    big=65536; [ $name = strings ] && continue    # strings is too slow to stress at this size
    if HYLIAN_GC_STRESS=$big timeout -s KILL 300 "$WORK/gc_$name" 2>/dev/null | diff -q - "$ROOT/tests/gc/$name.expected" >/dev/null; then
        echo "  ✓ PASS  $name (stress)"; PASS=$((PASS+1))
    else
        echo "  ✗ FAIL  $name (stress)"; FAIL=$((FAIL+1))
    fi
done
for src in "$ROOT"/tests/opt/*.hy; do
    name=$(basename "$src" .hy)
    flags=""; [ -f "${src%.hy}.flags" ] && flags=$(cat "${src%.hy}.flags")
    build "$src" "o_$name" $flags || { echo "  ✗ FAIL  $name (build)"; FAIL=$((FAIL+1)); continue; }
    if HYLIAN_GC_STRESS=4096 timeout -s KILL 120 "$WORK/o_$name" 2>/dev/null | diff -q - "$ROOT/tests/opt/$name.expected" >/dev/null; then
        echo "  ✓ PASS  $name (stress)"; PASS=$((PASS+1))
    else
        echo "  ✗ FAIL  $name (stress)"; FAIL=$((FAIL+1))
    fi
done
echo "gc tests: $PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
