#!/bin/sh
# ميزات لا يدعمها --legacy: نقارن VM و C11 بالمخرجات المتوقعة
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
status=0
for f in tests/v2/*.shaawi; do
    ./shaawi "$f" >"$tmp/vm.out" 2>&1
    cmp -s "$tmp/vm.out" "${f%.shaawi}.out" || { echo "FAIL (VM): $f"; status=1; }
    ./shaawi compile "$f" -o "$tmp/bin" >/dev/null 2>&1 && "$tmp/bin" >"$tmp/c.out" 2>&1 || echo FAILED >"$tmp/c.out"
    cmp -s "$tmp/c.out" "${f%.shaawi}.out" || { echo "FAIL (C11): $f"; status=1; }
done
[ $status = 0 ] && echo "v2 tests passed"
exit $status
