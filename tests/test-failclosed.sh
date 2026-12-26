#!/bin/sh
# Verifies the fail-closed contract: the guard unit provides all required
# functions, and S05autoupdate refuses every update type when the unit is
# absent (no fallback that flashes without board + manifest validation).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
GUARD="$ROOT/board/anyka/rootfs-overlay/etc/gc3-board-guard.sh"
S05="$ROOT/board/anyka/rootfs-overlay/etc/init.d/S05autoupdate"
pass=0; fail=0
ok()  { pass=$((pass+1)); echo "ok   $1"; }
no()  { fail=$((fail+1)); echo "FAIL $1"; }

# 1) a loaded guard provides every function S05 requires
# shellcheck source=/dev/null
( . "$GUARD"
  for fn in gc3_detect_board gc3_board_allow gc3_manifest_check gc3_tar_safe; do
      command -v "$fn" >/dev/null 2>&1 || exit 3
  done ) && ok "guard unit defines all 4 required functions" \
         || no "guard unit missing a required function"

# 2) without sourcing, the functions do not exist -> S05's GUARD_OK stays 0
( command -v gc3_board_allow >/dev/null 2>&1 && exit 3; exit 0 ) \
  && ok "functions absent when guard not sourced (GUARD_OK would be 0)" \
  || no "function leaked without sourcing"

# 3) structural guarantees in S05autoupdate (it can't run on a host: assert the
#    fail-closed wiring is present and there is no permissive fallback).
grepq() { grep -q "$1" "$S05"; }
grepq 'GUARD_OK=0' && ok "S05 initialises GUARD_OK=0" || no "no GUARD_OK init"
grepq 'FAIL-CLOSED' && ok "S05 has explicit FAIL-CLOSED handling" || no "no FAIL-CLOSED handling"
# guard() must reject when GUARD_OK != 1
awk '/^guard\(\)/{f=1} f&&/GUARD_OK.*=.*1.*\|\|.*return 1/{found=1} f&&/^}/{exit} END{exit !found}' "$S05" \
  && ok "guard() rejects when GUARD_OK != 1" || no "guard() lacks fail-closed return"
# package block: hard fail-closed + tar prescan + manifest check (no 'command -v' skip)
grepq '\[ "\$GUARD_OK" = 1 \] || pkg_reject' && ok "package block is fail-closed" || no "package block not fail-closed"
grepq 'gc3_tar_safe "\$PKG"' && ok "package block runs tar pre-scan before extract" || no "no tar pre-scan"
grepq 'mreason=\$(gc3_manifest_check' && ok "package block runs manifest validation unconditionally" || no "manifest validation is conditional"
# the package block's manifest check must NOT be skipped behind 'if command -v'
# (command -v is fine in the GUARD_OK init; it must not gate the validation call)
if grep -q 'if command -v gc3_manifest_check' "$S05"; then no "manifest validation skipped via 'if command -v'"; else ok "manifest validation not skippable"; fi
# bare rootfs/app call the guard too
grepq 'guard rootfs ""' && ok "bare ROOTFS update calls the guard" || no "bare ROOTFS bypasses guard"
grepq 'guard app ""'    && ok "bare APP update calls the guard" || no "bare APP bypasses guard"
grepq 'guard full '     && ok "full update calls the guard" || no "full bypasses guard"
# bare autoupdate-full.bin (no validated package) must be refused
grepq 'PKG_VALIDATED=0' && ok "S05 initialises PKG_VALIDATED=0" || no "no PKG_VALIDATED init"
grepq 'PKG_VALIDATED=1' && ok "package path marks PKG_VALIDATED=1" || no "package path never validates"
awk '/if \[ -f "\$FULL" \]/{f=1} f&&/PKG_VALIDATED.*=.*1.*\|\|/{found=1} f&&/guard full/{exit} END{exit !found}' "$S05" \
  && ok "bare full refused unless PKG_VALIDATED=1" || no "bare full not gated by PKG_VALIDATED"

echo "-----"
echo "fail-closed: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
