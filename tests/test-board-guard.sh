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
check reject av130   full   av130 "full + av130 (no AV130 full exists)"
check reject ev330   full   av130 "full mislabelled av130 on EV330"
check reject av130   full   ev330 "full ev330 tag on AV130 hw"
check accept av130   rootfs ""    "rootfs empty tag on AV130"
check reject av130   rootfs ev330 "rootfs + ev330 on AV130 (mismatch)"
check accept ev330   app    ev330 "app + ev330 on EV330 (match)"
check reject ev330   bogus  any   "unknown target"

# ---- real simulated board filesystems (not just GC3_FAKE_BOARD) ----
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
mkroot() { # mkroot <name> ; echoes a fresh root dir
    d="$TMP/$1"; mkdir -p "$d/usr/modules" "$d/etc/config"; echo "$d"; }
detect() { GC3_DETECT_ROOT="$1" gc3_detect_board; }
dcheck() { # dcheck <want> <root> <desc>
    got=$(detect "$2")
    if [ "$got" = "$1" ]; then pass=$((pass+1)); printf 'ok   detect %-36s -> %s\n' "$3" "$got"
    else fail=$((fail+1)); printf 'FAIL detect %-36s -> got %s want %s\n' "$3" "$got" "$1"; fi
}

R=$(mkroot ev330_isp);  : > "$R/etc/config/isp_sc2331_mipi_2lane_h3b_15fps.conf"
dcheck ev330 "$R" "EV330 by isp_sc2331 config"
R=$(mkroot ev330_mod);  : > "$R/usr/modules/sensor_sc2331.ko"
dcheck ev330 "$R" "EV330 by sensor_sc2331.ko"
R=$(mkroot av130_isp);  : > "$R/etc/config/isp_gc2053_mipi.conf"
dcheck av130 "$R" "AV130 by isp_gc2053 config"
R=$(mkroot av130_mod);  : > "$R/usr/modules/sensor_gc20c3.ko"
dcheck av130 "$R" "AV130 by sensor_gc20c3.ko"
R=$(mkroot none)
dcheck unknown "$R" "no sensor files -> unknown"
R=$(mkroot both); : > "$R/etc/config/isp_sc2331_x.conf"; : > "$R/etc/config/isp_gc2053_x.conf"
dcheck unknown "$R" "contradictory (both) -> unknown"

# and the guard decision on real detection: full must be refused on unknown/av130
realallow() { GC3_DETECT_ROOT="$2" gc3_board_allow "$1" "$3" >/dev/null 2>&1 && echo accept || echo reject; }
R=$(mkroot ev330_f); : > "$R/etc/config/isp_sc2331_a.conf"
[ "$(realallow full "$R" ev330)" = accept ] && { pass=$((pass+1)); echo "ok   full ev330 on real-EV330 fs -> accept"; } || { fail=$((fail+1)); echo "FAIL full on real EV330"; }
R=$(mkroot av130_f); : > "$R/usr/modules/sensor_gc20c3.ko"
[ "$(realallow full "$R" ev330)" = reject ] && { pass=$((pass+1)); echo "ok   full ev330 on real-AV130 fs -> reject"; } || { fail=$((fail+1)); echo "FAIL full on real AV130 not rejected"; }
R=$(mkroot unk_f)
[ "$(realallow full "$R" ev330)" = reject ] && { pass=$((pass+1)); echo "ok   full ev330 on unknown fs -> reject"; } || { fail=$((fail+1)); echo "FAIL full on unknown not rejected"; }

echo "-----"
echo "board-guard: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
