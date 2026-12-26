#!/bin/sh
# Host test for the firmware cross-flash guard (etc/gc3-board-guard.sh).
# No camera needed: GC3_FAKE_BOARD forces the detected board.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
GUARD="$HERE/../board/anyka/rootfs-overlay/etc/gc3-board-guard.sh"
# shellcheck source=/dev/null
. "$GUARD"

pass=0; fail=0
# check <expect accept|reject> <hw> <target> <board> <description>
check() {
    want=$1; hw=$2; tgt=$3; brd=$4; desc=$5
    reason=$(GC3_FAKE_BOARD="$hw" gc3_board_allow "$tgt" "$brd"); rc=$?
    got=reject; [ "$rc" -eq 0 ] && got=accept
    if [ "$got" = "$want" ]; then
        pass=$((pass+1)); printf 'ok   %-46s -> %s\n' "$desc" "$got"
    else
        fail=$((fail+1)); printf 'FAIL %-46s -> got %s, want %s (%s)\n' "$desc" "$got" "$want" "$reason"
    fi
}

# required cases
check accept ev330   full   ev330 "full + ev330 on EV330"
check reject av130   full   ev330 "full + ev330 on AV130"
check reject ev330   full   ""    "full without board"
check reject ev330   full   xyz   "full invalid board"
check accept ev330   rootfs any   "rootfs + any on EV330"
check accept av130   app    any   "app + any on AV130"
# extra safety cases
check reject unknown full   ev330 "full + ev330 on unknown hw"
check reject ev330   full   any   "full + any (must be board-specific)"
check accept av130   full   av130 "full + av130 on AV130"
check accept av130   rootfs ""    "rootfs empty tag on AV130"
check reject av130   rootfs ev330 "rootfs + ev330 on AV130 (mismatch)"
check accept ev330   app    ev330 "app + ev330 on EV330 (match)"
check reject ev330   bogus  any   "unknown target"

echo "-----"
echo "board-guard: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
