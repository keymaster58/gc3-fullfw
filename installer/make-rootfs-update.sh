#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 keymaster (GC3-FullFW)
#
# make-rootfs-update.sh: prepare a ROOTFS-only SD update from a built rootfs.
#
#   usage: installer/make-rootfs-update.sh <rootfs.squashfs> [outdir]
#
# Produces  <outdir>/root.sqsh4  and  <outdir>/root.sqsh4.md5 , ready to drop on
# the root of a FAT32 SD card (see docs/UPDATE.md). outdir defaults to ./dist.
set -eu
SRC=${1:?usage: $0 <rootfs.squashfs> [outdir]}
OUT=${2:-dist}
LIMIT=$((0x198000))   # ROOTFS partition size (1671168 bytes)

[ -f "$SRC" ] || { echo "no such file: $SRC" >&2; exit 1; }
# squashfs magic 'hsqs'
magic=$(dd if="$SRC" bs=1 count=4 2>/dev/null | od -An -tx1 | tr -d ' \n')
[ "$magic" = "68737173" ] || { echo "not a squashfs (magic $magic)" >&2; exit 1; }
sz=$(wc -c < "$SRC")
[ "$sz" -le "$LIMIT" ] || { echo "too big: $sz > $LIMIT (ROOTFS partition)" >&2; exit 1; }

mkdir -p "$OUT"
cp "$SRC" "$OUT/root.sqsh4"
( cd "$OUT" && md5sum root.sqsh4 > root.sqsh4.md5 )
echo "wrote $OUT/root.sqsh4 ($sz bytes, limit $LIMIT) + root.sqsh4.md5"
echo "copy both to the SD card root and power-cycle the camera."
