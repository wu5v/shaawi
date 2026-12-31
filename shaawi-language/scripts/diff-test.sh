#!/bin/sh
# Differential test: v2 (default AST/IR VM) must agree with --legacy (Stage 0)
# AND with the C11 native backend (IR -> C11) on all shared examples and edge cases.
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
status=0
for f in examples/*.shaawi tests/diff/*.shaawi; do
    # v1 (--legacy) vs v2 (default VM)
    for v in v1 v2; do
        flag=--legacy; [ $v = v2 ] && flag=
        if ./shaawi build $flag "$f" -o "$tmp/$v.swb" >/dev/null 2>&1 &&
           ./shaawi run "$tmp/$v.swb" >"$tmp/$v.out" 2>/dev/null; then :; else echo REJECTED >"$tmp/$v.out"; fi
    done
    cmp -s "$tmp/v1.out" "$tmp/v2.out" || { echo "DIFF (v1 vs v2): $f"; status=1; }

    # v2 (default VM) vs C11 native binary
    if ./shaawi compile "$f" -o "$tmp/nat_bin" >/dev/null 2>&1 &&
       "$tmp/nat_bin" >"$tmp/c.out" 2>/dev/null; then :; else echo REJECTED >"$tmp/c.out"; fi
    cmp -s "$tmp/v2.out" "$tmp/c.out" || { echo "DIFF (v2 vs C11): $f"; status=1; }
done
[ $status = 0 ] && echo "v1/v2/C11 differential test passed"
exit $status
