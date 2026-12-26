#!/bin/sh
# Run all host-side tests. No camera, no vendor SDK, no flashing.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
rc=0

echo "== board cross-flash guard =="
sh "$HERE/test-board-guard.sh" || rc=1
echo

echo "== update manifest validation =="
sh "$HERE/test-manifest.sh" || rc=1
echo

echo "== fail-closed update contract =="
sh "$HERE/test-failclosed.sh" || rc=1
echo

echo "== packager target<->board rules =="
sh "$HERE/test-packager.sh" || rc=1
echo

echo "== json_escape (C unit) =="
CC=${CC:-cc}
BIN=$(mktemp)
if "$CC" -O2 -Wall -Wextra -std=gnu99 \
      -I "$ROOT/package/ipcd/local-src/src/ipcd/include" \
      "$HERE/test-jsonesc.c" \
      "$ROOT/package/ipcd/local-src/src/ipcd/src/jsonesc.c" \
      -o "$BIN"; then
    "$BIN" || rc=1
else
    echo "FAIL jsonesc did not compile"; rc=1
fi
rm -f "$BIN"
echo

echo "== ts_mux (C unit, no external deps) =="
BIN2=$(mktemp)
if "$CC" -O2 -Wall -Wextra -std=gnu99 \
      -I "$ROOT/package/ipcd/local-src/src/ipcd/include" \
      "$HERE/test-tsmux.c" \
      "$ROOT/package/ipcd/local-src/src/ipcd/src/ts_mux.c" \
      -o "$BIN2"; then
    "$BIN2" || rc=1
else
    echo "FAIL ts_mux did not compile"; rc=1
fi
rm -f "$BIN2"
echo

[ "$rc" -eq 0 ] && echo "ALL TESTS PASSED" || echo "SOME TESTS FAILED"
exit $rc
