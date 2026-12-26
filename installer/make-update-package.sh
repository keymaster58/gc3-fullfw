#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 keymaster (GC3-FullFW)
#
# make-update-package.sh — build a GC3-FullFW update package (update.gc3fw).
#
#   usage: make-update-package.sh <image> <rootfs|app|full> [version] [outfile]
#
# The package is a plain (uncompressed) tar holding:
#   manifest      format=1, target=<t>, version=<v>, image=<name>
#   <image>       root.sqsh4 | app.sqsh4 | autoupdate-full.bin
#   SHA256SUMS    sha256 of the image + manifest (checked with `sha256sum -c`)
#
# Drop it on the root of a FAT32 SD card, or upload it on the WebUI Config page.
# S05autoupdate verifies the sha256, reads the target and flashes with read-back
# verify. outfile defaults to ./update.gc3fw.
set -eu

IMG=${1:?usage: $0 <image> <rootfs|app|full> [version] [outfile]}
TGT=${2:?target must be rootfs, app or full}
VER=${3:-unknown}
OUT=${4:-update.gc3fw}

case "$TGT" in
  rootfs) NAME=root.sqsh4;          LIMIT=1671168 ;;   # mtd5
  app)    NAME=app.sqsh4;           LIMIT=4145152 ;;   # mtd7
  full)   NAME=autoupdate-full.bin; LIMIT=8388608 ;;   # mtd4+5+7
  *) echo "target must be rootfs, app or full (got '$TGT')" >&2; exit 1 ;;
esac

# Board tag for the cross-flash guard in S05autoupdate. Override with BOARD=.
# Safe target<->board combinations are ENFORCED here (and again by the guard on
# the camera, which does not trust this field):
#   full        -> EV330 ONLY. A full image carries the EV330 kernel; there is
#                  no AV130 full image (AV130 keeps its stock kernel), so an
#                  'av130' or 'any' full would be a cross-flash brick hazard.
#   rootfs/app  -> 'any' (board-neutral: one image serves both boards).
if [ -z "${BOARD:-}" ]; then
  case "$TGT" in full) BOARD=ev330 ;; *) BOARD=any ;; esac
fi
case "$TGT" in
  full)
    if [ "$BOARD" != ev330 ]; then
      echo "error: full images are EV330-only (a full image contains the EV330 kernel)." >&2
      echo "       BOARD='$BOARD' is refused. There is no AV130 full image — the AV130" >&2
      echo "       keeps its stock kernel; ship a 'rootfs' package (BOARD=any) instead." >&2
      exit 1
    fi ;;
  rootfs|app)
    if [ "$BOARD" != any ]; then
      echo "error: '$TGT' images are board-neutral; BOARD must be 'any' (got '$BOARD')." >&2
      exit 1
    fi ;;
esac

[ -f "$IMG" ] || { echo "no such image: $IMG" >&2; exit 1; }
SZ=$(wc -c < "$IMG")
[ "$SZ" -le "$LIMIT" ] || { echo "image too big: $SZ > $LIMIT for target $TGT" >&2; exit 1; }

# resolve OUT to an absolute path before we cd into the temp dir
case "$OUT" in /*) OUTABS=$OUT ;; *) OUTABS=$(pwd)/$OUT ;; esac

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
cp "$IMG" "$TMP/$NAME"
printf 'format=1\ntarget=%s\nversion=%s\nboard=%s\nimage=%s\n' "$TGT" "$VER" "$BOARD" "$NAME" > "$TMP/manifest"
( cd "$TMP" && sha256sum "$NAME" manifest > SHA256SUMS )
( cd "$TMP" && tar cf "$OUTABS" manifest "$NAME" SHA256SUMS )

echo "wrote $OUT"
echo "  target : $TGT"
echo "  board  : $BOARD"
echo "  image  : $NAME ($SZ bytes, limit $LIMIT)"
echo "  version: $VER"
echo "  sha256 : $(cd "$TMP" && sha256sum "$NAME" | cut -d' ' -f1)"
echo "Copy it to the SD card root, or upload it on the WebUI Config page."
