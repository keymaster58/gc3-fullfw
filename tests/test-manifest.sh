#!/bin/sh
# Host test for update-package manifest validation (gc3_manifest_check) and the
# make-update-package.sh packager. No camera needed.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
GUARD="$ROOT/board/anyka/rootfs-overlay/etc/gc3-board-guard.sh"
MK="$ROOT/installer/make-update-package.sh"
# shellcheck source=/dev/null
. "$GUARD"

WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
pass=0; fail=0
want() { # want <accept|reject> <dir> <desc>
    reason=$(gc3_manifest_check "$2"); rc=$?
    got=reject; [ "$rc" -eq 0 ] && got=accept
    if [ "$got" = "$1" ]; then pass=$((pass+1)); printf 'ok   %-42s -> %s\n' "$3" "$got"
    else fail=$((fail+1)); printf 'FAIL %-42s -> got %s want %s (%s)\n' "$3" "$got" "$1" "$reason"; fi
}
unpack() { # unpack <pkg> <destdir>
    mkdir -p "$2"; ( cd "$2" && tar xf "$1" ); }

# build a valid rootfs package and a valid full package
head -c 1000 /dev/zero > "$WORK/root.sqsh4"
head -c 1000 /dev/zero > "$WORK/full.bin"
( cd "$WORK" && sh "$MK" root.sqsh4 rootfs 1.6.0 rootfs.gc3fw >/dev/null )
( cd "$WORK" && BOARD=ev330 sh "$MK" full.bin full 1.6.0 full.gc3fw >/dev/null )

unpack "$WORK/rootfs.gc3fw" "$WORK/u_rootfs"
want accept "$WORK/u_rootfs" "valid rootfs package"

unpack "$WORK/full.gc3fw" "$WORK/u_full"
want accept "$WORK/u_full" "valid full package"

# duplicate key
cp -r "$WORK/u_rootfs" "$WORK/u_dup"
echo "target=app" >> "$WORK/u_dup/manifest"
want reject "$WORK/u_dup" "duplicate target key"

# unexpected key
cp -r "$WORK/u_rootfs" "$WORK/u_badkey"
echo "evil=1" >> "$WORK/u_badkey/manifest"
want reject "$WORK/u_badkey" "unexpected key"

# wrong format
cp -r "$WORK/u_rootfs" "$WORK/u_fmt"
sed -i 's/^format=1/format=2/' "$WORK/u_fmt/manifest"
want reject "$WORK/u_fmt" "unsupported format"

# image name mismatch (manifest says a different image than the target implies)
cp -r "$WORK/u_rootfs" "$WORK/u_img"
sed -i 's/^image=.*/image=evil.bin/' "$WORK/u_img/manifest"
want reject "$WORK/u_img" "image name mismatch"

# stray extra file in the package
cp -r "$WORK/u_rootfs" "$WORK/u_extra"
echo x > "$WORK/u_extra/extra.bin"
want reject "$WORK/u_extra" "stray extra file"

# SHA256SUMS does not cover the image
cp -r "$WORK/u_rootfs" "$WORK/u_sha"
grep -v 'root.sqsh4' "$WORK/u_sha/SHA256SUMS" > "$WORK/u_sha/SHA256SUMS.new"
mv "$WORK/u_sha/SHA256SUMS.new" "$WORK/u_sha/SHA256SUMS"
want reject "$WORK/u_sha" "SHA256SUMS missing image"

# unknown target
cp -r "$WORK/u_rootfs" "$WORK/u_tgt"
sed -i 's/^target=rootfs/target=weird/' "$WORK/u_tgt/manifest"
want reject "$WORK/u_tgt" "unknown target"

# packager writes the board tag we expect
if grep -q '^board=ev330$' "$WORK/u_full/manifest"; then
    pass=$((pass+1)); echo "ok   packager writes board=ev330 for full"
else
    fail=$((fail+1)); echo "FAIL packager board tag for full"
fi
if grep -q '^board=any$' "$WORK/u_rootfs/manifest"; then
    pass=$((pass+1)); echo "ok   packager writes board=any for rootfs"
else
    fail=$((fail+1)); echo "FAIL packager board tag for rootfs"
fi

echo "-----"
echo "manifest: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
