#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 keymaster (GC3-FullFW)
#
# make-sources.sh: assemble the GPL/LGPL source bundle for a GC3-FullFW
# release, so every bundled binary has its complete corresponding source.
#
#   usage: installer/make-sources.sh <buildroot-output-dir> <version>
#
# <buildroot-output-dir> is the Buildroot "output" directory of a build of this
# external tree. Run `make legal-info` there first: it collects the source and
# licence of busybox and dropbear under output/legal-info/.
#
set -eu

O=$(readlink -f "${1:?usage: $0 <buildroot-output-dir> <version>}")
VERSION=${2:?usage: $0 <buildroot-output-dir> <version>}
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)

TAROPTS="--sort=name --owner=0 --group=0 --numeric-owner --mtime=@0"
L="$O/legal-info"
DIST="$REPO/dist"
B="$DIST/gc3-fullfw-sources-$VERSION"
rm -rf "$B"
mkdir -p "$B/buildroot-packages" "$B/ipcd" "$B/installer"

# --- GPL/LGPL packages whose source Buildroot's legal-info collected ----------
if [ -d "$L/sources" ]; then
    for p in busybox dropbear; do
        d=$(ls -d "$L/sources/$p-"* 2>/dev/null | head -1 || true)
        [ -n "$d" ] && cp -r "$d" "$B/buildroot-packages/" || echo "note: $p not in legal-info (add it and re-run 'make legal-info')" >&2
    done
    [ -d "$L/licenses" ]   && cp -r "$L/licenses"   "$B/buildroot-legal-licenses"
    [ -f "$L/manifest.csv" ] && cp "$L/manifest.csv" "$B/"
else
    echo "WARNING: no $L -- run 'make legal-info' in the Buildroot output first." >&2
fi

# --- Linux kernel: the vendor tarball this tree builds + its config -----------
KT=$(find "$REPO/dl" "$O/.." -maxdepth 3 -name 'linux-ak-4.4.192.tar.gz' 2>/dev/null | head -1 || true)
if [ -n "$KT" ]; then
    cp "$KT" "$B/linux-ak-4.4.192.tar.gz"
else
    echo "note: kernel tarball linux-ak-4.4.192.tar.gz not found locally; it is the" >&2
    echo "      Tuya BSP kernel: https://github.com/tuya/tuya-bsp-gpl-public-components" >&2
    echo "kernel source: Tuya BSP, https://github.com/tuya/tuya-bsp-gpl-public-components (linux-4.4.192)" > "$B/KERNEL-SOURCE.txt"
fi
cp "$REPO/board/anyka/linux.config" "$B/linux.config" 2>/dev/null || true

# --- static BusyBox / mksquashfs build inputs (installer) ---------------------
cp -r "$REPO/installer/busybox-src" "$B/installer/busybox-src"

# --- ipcd: source only (never the firmware dumps or decompiled vendor libs) ---
if [ -d "$REPO/package/ipcd/local-src" ]; then
    ( cd "$REPO/package/ipcd/local-src"
      tar $TAROPTS -czf "$B/ipcd/ipcd-src.tar.gz" \
          --exclude='*/firmware' --exclude='*/ghidra' --exclude='*/dumps' \
          --exclude='*.so' --exclude='*.ko' --exclude='x-tools*' \
          LICENSE README* src 2>/dev/null || tar $TAROPTS -czf "$B/ipcd/ipcd-src.tar.gz" src )
fi
cp "$REPO/package/ipcd/"*.patch "$B/ipcd/" 2>/dev/null || true

# --- project licences + notices ----------------------------------------------
cp -r "$REPO/installer/licenses" "$B/licenses"
cp "$REPO/THIRD-PARTY.md" "$B/THIRD-PARTY.md"
cp "$REPO/LICENSE" "$B/LICENSE-this-project.txt"
[ -f "$REPO/configs/gncc_gc3_defconfig" ] && cp "$REPO/configs/gncc_gc3_defconfig" "$B/" || \
  cp "$REPO"/configs/*defconfig "$B/" 2>/dev/null || true

# --- pack ---------------------------------------------------------------------
TAR="$DIST/gc3-fullfw-sources-$VERSION.tar"
tar $TAROPTS -C "$DIST" -cf "$TAR" "gc3-fullfw-sources-$VERSION"
( cd "$DIST" && sha256sum "$(basename "$TAR")" > "$(basename "$TAR").sha256" )
echo "source bundle: $TAR"
du -sh "$B" "$TAR" 2>/dev/null | awk '{print $1, $2}'
