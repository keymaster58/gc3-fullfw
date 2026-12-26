#!/bin/sh
# ShellCheck every shell script in the repo (POSIX sh dialect), failing on
# warning-or-higher. Used by CI and locally. Skips the vendor toolchain and .git.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 1

list=$(
  { grep -rIl '^#!/bin/sh' . 2>/dev/null; find . -name '*.sh' 2>/dev/null; } \
    | grep -vE '/toolchain/|/\.git/' | sort -u
)

rc=0
for s in $list; do
    [ -f "$s" ] || continue
    if ! shellcheck -s sh --severity=warning "$s"; then rc=1; fi
done
[ "$rc" -eq 0 ] && echo "shellcheck: all scripts clean (warning+)" || echo "shellcheck: findings above"
exit $rc
