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

# missing target field
cp -r "$WORK/u_rootfs" "$WORK/u_notgt"
grep -v '^target=' "$WORK/u_notgt/manifest" > "$WORK/u_notgt/m2"; mv "$WORK/u_notgt/m2" "$WORK/u_notgt/manifest"
want reject "$WORK/u_notgt" "missing target field"

# missing image field
cp -r "$WORK/u_rootfs" "$WORK/u_noimg"
grep -v '^image=' "$WORK/u_noimg/manifest" > "$WORK/u_noimg/m2"; mv "$WORK/u_noimg/m2" "$WORK/u_noimg/manifest"
want reject "$WORK/u_noimg" "missing image field"

# image is a symlink, not a regular file
cp -r "$WORK/u_rootfs" "$WORK/u_sym"
rm -f "$WORK/u_sym/root.sqsh4"; ln -s /etc/passwd "$WORK/u_sym/root.sqsh4"
want reject "$WORK/u_sym" "image is a symlink"

# a sub-directory inside the package
cp -r "$WORK/u_rootfs" "$WORK/u_dir"
mkdir -p "$WORK/u_dir/sub"
want reject "$WORK/u_dir" "sub-directory in package"

# CRLF line endings must be tolerated (values are stripped with tr), not break parsing
cp -r "$WORK/u_rootfs" "$WORK/u_crlf"
sed 's/$/\r/' "$WORK/u_rootfs/manifest" > "$WORK/u_crlf/manifest"
want accept "$WORK/u_crlf" "CRLF line endings tolerated"
# a newline-smuggled extra key must be caught as an unexpected key
cp -r "$WORK/u_rootfs" "$WORK/u_inj"
printf 'board=any\nevil=1\n' >> "$WORK/u_inj/manifest"
want reject "$WORK/u_inj" "smuggled extra key rejected"

# ---- tar name pre-scan (gc3_tar_safe) ----
( cd "$WORK" && tar cf good.tar -C u_rootfs manifest SHA256SUMS root.sqsh4 )
if gc3_tar_safe "$WORK/good.tar" >/dev/null 2>&1; then pass=$((pass+1)); echo "ok   tar prescan: clean tar accepted"; else fail=$((fail+1)); echo "FAIL tar prescan clean"; fi
# tar with a traversal entry
mkdir -p "$WORK/evil"; : > "$WORK/evil/manifest"; : > "$WORK/evil/root.sqsh4"; : > "$WORK/evil/SHA256SUMS"
( cd "$WORK/evil" && tar cf "$WORK/trav.tar" manifest SHA256SUMS root.sqsh4 ../evil/root.sqsh4 2>/dev/null )
if gc3_tar_safe "$WORK/trav.tar" >/dev/null 2>&1; then fail=$((fail+1)); echo "FAIL tar prescan traversal accepted"; else pass=$((pass+1)); echo "ok   tar prescan: traversal entry rejected"; fi
# tar with a sub-directory entry
( cd "$WORK/u_rootfs" && mkdir -p sub && : > sub/x && tar cf "$WORK/subdir.tar" manifest SHA256SUMS root.sqsh4 sub && rm -rf sub )
if gc3_tar_safe "$WORK/subdir.tar" >/dev/null 2>&1; then fail=$((fail+1)); echo "FAIL tar prescan subdir accepted"; else pass=$((pass+1)); echo "ok   tar prescan: sub-directory rejected"; fi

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
