#!/usr/bin/env bash
# Builds everything and runs every Windows test at the same time, each with its own port, folder and off-screen spot.
# Needs Python with Pillow (pip install pillow).
cd "$(dirname "$0")/.."
mkdir -p build/out
rm -f build/out/*

if ! { ./build.sh && tests/build_tests.sh; } > build/build.log 2>&1; then
    grep -E "error|undefined|missing|install" build/build.log
    exit 1
fi
echo "build warnings: $(grep -c "warning:" build/build.log)"

run() {
    local name=$1
    shift
    (
        timeout 100 "$@" > "build/out/$name.txt" 2>&1
        echo $? > "build/out/$name.code"
    ) &
}
for t in unit_core unit_clip unit_ui hook_check; do run $t ./build/$t.exe; done
y=3000
for t in $(python tests/e2e.py --list); do
    POS=6000,$y run "e2e_$t" python tests/e2e.py "$t"
    y=$((y + 1200))
done
wait

bad=0
for c in build/out/*.code; do
    name=$(basename "$c" .code)
    echo "== $name: $(tail -1 "build/out/$name.txt")"
    grep -E "^FAIL|Traceback|Error" "build/out/$name.txt"
    [ "$(cat "$c")" = 0 ] || bad=1
done
[ $bad = 0 ] && echo "ALL PASSED" || echo "SOMETHING FAILED"
exit $bad
