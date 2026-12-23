# GC3-FullFW first-install card (wifitest factory hook)

Converts a **stock** GNCC GC3 (Anyka AK3918EV330, SmartSens SC2331) to GC3-FullFW
over the stock firmware's factory `wifitest` hook — copyright-clean: the card
carries only free software; every Anyka vendor library/module is read from the
camera's own flash during the install and never redistributed.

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

* Flashes only **KERNEL** and our free **ROOTFS**. The stock **APP** partition
  is left untouched and keeps serving the vendor `.so`/`.ko` at `/usr` (ro).
* The two vendor files that live in the stock ROOTFS — `cfg80211.ko` and the
  SC2331 ISP tuning — are copied into the camera's **CONFIG** partition during
  install (`cfg80211.ko` is gzip-compressed to fit the ~400 K jffs2; the
  firmware gunzips it at boot in `S40wifi`).
* Result: no Anyka blob is ever on the card or in any image we ship.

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
