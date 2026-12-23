# BusyBox (bundled binary) — GPLv2 source/notice

The file `installer/card/busybox` is a statically-linked ARM build of
**BusyBox 1.36.1**, bundled so the install card works without any build step.

BusyBox is free software under the **GNU General Public License v2** (see
`COPYING` in this folder). We redistribute the binary; to comply with the GPL
we provide the complete corresponding source and the exact configuration used:

- **Upstream source:** BusyBox 1.36.1, from <https://busybox.net/downloads/>
  (tag `1_36_1`, also mirrored at <https://github.com/mirror/busybox>).
  Unmodified upstream — we applied no source patches.
- **Build configuration:** `busybox-1.36.1.config` in this folder.
- **License:** `COPYING` (GPLv2).

## Rebuild it yourself

```sh
curl -LO https://busybox.net/downloads/busybox-1.36.1.tar.bz2
tar xf busybox-1.36.1.tar.bz2 && cd busybox-1.36.1
cp ../busybox-1.36.1.config .config
export CROSS_COMPILE=arm-anykav500-linux-uclibcgnueabi-   # the AK3918 toolchain
make ARCH=arm oldconfig
make ARCH=arm -j"$(nproc)" busybox
arm-anykav500-linux-uclibcgnueabi-strip busybox
```

The result is byte-for-byte reproducible with the same toolchain
(Buildroot 2018.02.7, GCC 4.9.4, uClibc-ng). The config enables the applets the
installer needs, including `ash`, `mkpasswd`, `gzip`/`gunzip`, `tr`, `dd`,
`mount`, `mtd`-free tooling and the usual coreutils.
