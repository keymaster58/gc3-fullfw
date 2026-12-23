# Cutting a GC3-FullFW release

A release is a Git tag plus a set of downloadable assets. The repo holds only
source and the free scripts; the binaries (kernel, rootfs image, the install
card) are built and attached to the GitHub release, never committed.

## 1. Build the firmware

Build the Buildroot external tree (see `docs/02-building.md`). This produces, in
the Buildroot output:

- `output/images/uImage` — the kernel
- `output/images/rootfs.squashfs` — the ROOTFS (contains ipcd + the web UI)
- `src/mtdflash/mtdflash` (from `board/anyka/mtdflash.c`) — the flash writer

The vendor libraries are **not** part of the build output and are never shipped;
they are extracted on the camera at install time.

## 2. Assemble the release assets

Set `V` to the version, e.g. `V=1.0`.

**Install card** (`gc3-fullfw-installer.zip`) — the first-install SD card:

```sh
mkdir -p dist/card/wifitest
cp installer/card/{wifi_test.sh,install.sh,busybox,settings.txt,README.txt} dist/card/wifitest/
cp output/images/uImage          dist/card/wifitest/uImage
cp output/images/rootfs.squashfs dist/card/wifitest/root.sqsh4
cp src/mtdflash/mtdflash          dist/card/wifitest/mtdflash
(cd dist/card && zip -r ../gc3-fullfw-installer.zip wifitest)
```

**ROOTFS update** (`root.sqsh4` + `.md5`) — for cameras already on GC3-FullFW:

```sh
installer/make-rootfs-update.sh output/images/rootfs.squashfs dist
```

**Source bundle** (GPL/LGPL corresponding source) — run `make legal-info` in the
Buildroot output first, then:

```sh
installer/make-sources.sh <buildroot-output-dir> "$V"   # -> dist/gc3-fullfw-sources-$V.tar(.sha256)
```

## 3. Tag and upload

```sh
git tag -a "v$V" -m "GC3-FullFW v$V"
git push origin "v$V"
gh release create "v$V" \
  dist/gc3-fullfw-installer.zip \
  dist/root.sqsh4 dist/root.sqsh4.md5 \
  dist/gc3-fullfw-sources-$V.tar dist/gc3-fullfw-sources-$V.tar.sha256 \
  --title "GC3-FullFW v$V" --notes-file RELEASE-NOTES.md
```

## 4. Release notes

Update `RELEASE-NOTES.md` before tagging. Always state **whether the kernel
changed** — if it did, users must use the full install card, not a ROOTFS-only
update (see `docs/UPDATE.md`).

## Asset summary

| Asset | For |
| --- | --- |
| `gc3-fullfw-installer.zip` | first install from stock firmware |
| `root.sqsh4` + `root.sqsh4.md5` | updating a camera already on GC3-FullFW |
| `gc3-fullfw-sources-<V>.tar` + `.sha256` | GPL/LGPL corresponding source |
