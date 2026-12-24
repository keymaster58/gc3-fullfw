# GC3-FullFW first-install card (wifitest factory hook)

Converts a **stock** GNCC GC3 to GC3-FullFW over the stock firmware's factory
`wifitest` hook — copyright-clean: the card carries only free software; every
Anyka vendor library/module, and the proprietary ISP tuning, is read from the
camera's own flash during the install and never redistributed. The GC3 ships
with more than one internal board (Anyka AK3918EV330/SC2331 or AV130/gc20c3);
one card serves both — `install.sh` detects which one it is on.

## What ends up on the SD card

```
wifitest/
  wifi_test.sh    entry point the stock hook runs (starts busybox from RAM)
  install.sh      the installer (readable shell)
  busybox         static ARM BusyBox 1.36.1 (GPLv2; source in ../busybox-src)
  mtdflash        flash writer with read-back verify (this project; src/mtdflash)
  uImage          Linux kernel (GPLv2; built by the Buildroot tree here)
  root.sqsh4      GC3-FullFW rootfs (ipcd + BusyBox + Dropbear; NO vendor blobs)
  settings.txt    Wi-Fi / login / NTP
  README.txt      end-user instructions
```

`busybox` is **bundled** (GPLv2 — see `busybox-src/`), so building the card
needs no extra toolchain step for it. `uImage` and `root.sqsh4` come out of the
Buildroot build in this repo (`board/anyka/`); `mtdflash` builds from
`src/mtdflash`.

## How the install stays copyright-clean

* Flashes **KERNEL + ROOTFS** on EV330, and **ROOTFS only** on AV130
  (its stock kernel is kept). The stock **APP** partition is left untouched on
  both and keeps serving the vendor `.so`/`.ko` at `/usr` (ro).
* The vendor files that live in the stock ROOTFS — `cfg80211.ko` and the
  proprietary ISP tuning (`isp_sc2331…` on an EV330 board, `isp_gc20c3…` on an AV130) — are
  copied into the camera's **CONFIG** partition during install (`cfg80211.ko` is
  gzip-compressed to fit the ~400 K jffs2; the firmware gunzips it at boot in
  `S40wifi`).
* Result: no Anyka blob is ever on the card or in any image we ship. (`root.sqsh4`
  does carry two mainline Linux USB modules, `usbcore`/`usb-common`, which are
  GPL — see `THIRD-PARTY.md` — needed so GC3 Wi-Fi works after the stock rootfs
  is replaced.)

## Build the card

```sh
# after a normal Buildroot build of this tree produced uImage + rootfs.squashfs:
mkdir -p sdcard/wifitest
cp installer/card/{wifi_test.sh,install.sh,busybox,settings.txt,README.txt} sdcard/wifitest/
cp installer/card/busybox sdcard/wifitest/busybox        # bundled GPL binary
cp output/images/uImage          sdcard/wifitest/uImage
cp output/images/rootfs.squashfs sdcard/wifitest/root.sqsh4
cp src/mtdflash/mtdflash         sdcard/wifitest/mtdflash
# copy the wifitest/ folder to the root of a FAT32 card; edit settings.txt.
```

See `card/README.txt` for the end-user flow and the LED codes.
