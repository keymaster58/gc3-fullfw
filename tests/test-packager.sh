#!/bin/sh
# Host test for make-update-package.sh: only safe target<->board combinations
# may be packaged. full = EV330 only; rootfs/app = any only.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
MK="$ROOT/installer/make-update-package.sh"
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
pass=0; fail=0

# dummy images within partition limits
head -c 4096 /dev/zero > "$WORK/root.bin"
head -c 4096 /dev/zero > "$WORK/app.bin"
head -c 4096 /dev/zero > "$WORK/full.bin"

run() { # run <want ok|err> <BOARD or -> <img> <target> <desc>
    want=$1; b=$2; img=$3; tgt=$4; desc=$5
    if [ "$b" = "-" ]; then
        ( cd "$WORK" && sh "$MK" "$img" "$tgt" 1.6.0 out.gc3fw ) >/dev/null 2>&1
    else
        ( cd "$WORK" && BOARD="$b" sh "$MK" "$img" "$tgt" 1.6.0 out.gc3fw ) >/dev/null 2>&1
    fi
    rc=$?
    got=ok; [ "$rc" -ne 0 ] && got=err
    if [ "$got" = "$want" ]; then pass=$((pass+1)); printf 'ok   %-44s -> %s\n' "$desc" "$got"
    else fail=$((fail+1)); printf 'FAIL %-44s -> got %s want %s\n' "$desc" "$got" "$want"; fi
}

run ok  -      full.bin full   "full default board (-> ev330)"
run ok  ev330  full.bin full   "BOARD=ev330 full"
run err av130  full.bin full   "BOARD=av130 full (no AV130 full) must fail"
run err any    full.bin full   "BOARD=any full must fail"
run err bogus  full.bin full   "BOARD=bogus full must fail"
run ok  -      root.bin rootfs "rootfs default (-> any)"
run ok  any    root.bin rootfs "BOARD=any rootfs"
run err ev330  root.bin rootfs "BOARD=ev330 rootfs must fail (neutral only)"
run ok  -      app.bin  app    "app default (-> any)"
run err av130  app.bin  app    "BOARD=av130 app must fail (neutral only)"

# the produced full package must actually carry board=ev330
( cd "$WORK" && BOARD=ev330 sh "$MK" full.bin full 1.6.0 ok.gc3fw ) >/dev/null 2>&1
mkdir -p "$WORK/ck" && ( cd "$WORK/ck" && tar xf "$WORK/ok.gc3fw" )
if grep -q '^board=ev330$' "$WORK/ck/manifest"; then pass=$((pass+1)); echo "ok   full package manifest carries board=ev330"
else fail=$((fail+1)); echo "FAIL full package board tag"; fi

echo "-----"
echo "packager: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
