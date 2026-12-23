# GC3-FullFW — release notes

**Version:** 1.1-gc3-fullfw (ipcd `1.1-gc3-fullfw`)
**Target:** GNCC GC3 / Anyka AK3918EV330 (ANYKAH3B board, SmartSens SC2331)

## Changes in 1.1

- **Full Home Assistant device over MQTT:** auto-discovery now creates switches
  (motion actions, voice announcement, OSD), a motion-threshold number, day/night
  and language selects, sensors (motion level, Wi-Fi RSSI, uptime, firmware) and
  a reboot button — all under one device, with commands and state round-tripped.
- **MQTT availability (Last-Will):** Home Assistant shows the camera online /
  offline instead of leaving stale values when it drops.
- **Update package (`update.gc3fw`):** one signed-by-sha256 file for both the SD
  card and the web UI. It carries the image, a `SHA256SUMS` and a manifest naming
  the target partition, so integrity is verified end-to-end (not just that the
  flash matches the upload). See `docs/UPDATE.md`.
- **Web firmware update now updates the ROOTFS:** upload `update.gc3fw` on the
  Config page; its sha256 is checked on upload (a corrupt file is rejected
  without a reboot) and again before flashing.
- **Visible firmware version:** the web UI **Stats** page now shows the running
  version, so you can tell at a glance whether a newer release is out.
- **Fixed: no auto-reboot after an SD/ROOTFS flash.** The boot-time updater
  called busybox applets without the `busybox` prefix inside its RAM chroot,
  where no applet symlinks exist, so `reboot` silently did nothing. It now calls
  them explicitly; a verified flash reboots on its own again.
- Fixed the missing navigation buttons on the web UI auth page.
- Installer and updater LED: the flash phase uses the **white** LED (stock only
  blinks red), so you can always tell "writing firmware" from "stuck in stock".
- See `docs/HOMEASSISTANT.md`. Kernel unchanged → update via `update.gc3fw`.

A fully local, cloud-free RTSP/ONVIF camera firmware. Everything runs on-device;
no Chinese cloud, no phone app required. Fonts, sounds and the web UI are
embedded in the `ipcd` binary, so the firmware works **without an SD card**.

## Features

- **Video:** H.264 and H.265, main + sub streams over RTSP, MJPEG live preview,
  JPEG snapshot.
- **Image:** brightness/contrast, flip/mirror, permanent rotation, sharpening
  toggle.
- **Day / night:** IR-cut control, vendor `soft_ps` detector, IR LED.
- **Audio:** microphone in (RTSP), **two-way audio** via the ONVIF RTSP
  backchannel **and** a browser push-to-talk page (`/talk`), configurable
  speaker volume, optional AEC.
- **Motion detection:** 32×24-cell detector with **detection zones**, a **live
  level** readout for easy calibration, a per-cell noise gate, hysteresis, and
  an **arm/disarm** master switch (web + MQTT/Home-Assistant). Actions on
  motion: ONVIF event, webhook, MQTT state, SD snapshot, and a **spoken
  announcement** (6 languages, selectable in the UI).
- **OSD:** burned-in date/time + optional camera name, contrasting outline for
  readability, configurable position/size and time zone (auto DST).
- **Privacy zones:** up to 4 masked rectangles, burned into both streams.
- **ONVIF:** Profile S device/media/events, audio in + out advertised,
  Surveillance-Station compatible (SetVideoEncoderConfiguration applied for
  real; fixed profiles reported honestly). No fake PTZ.
- **Web UI:** wifi setup/captive portal, live stats (with the running firmware
  version), capture config, image, privacy, motion, OSD, talk, auth — plus a
  **System** panel: reboot, config backup/restore, and **web firmware update**
  (upload an `update.gc3fw` package, sha256-verified, staged to SD, flashed on
  boot with read-back verify).
- **MQTT / Home Assistant:** full auto-discovered device — motion sensor,
  arm/announce/OSD switches, threshold number, day-night and language selects,
  RSSI / uptime / firmware sensors and a reboot button, with Last-Will
  availability. See `docs/HOMEASSISTANT.md`.
- **Safe flashing:** `mtdflash` writes with read-back verify and feeds the
  watchdog; `S05autoupdate` verifies an `update.gc3fw` package by sha256, then
  applies the ROOTFS / APP / full image at boot before the watchdog is armed and
  reboots only on a verified flash.

## Copyright / redistribution

This source tree contains **only freely-redistributable code** — the `ipcd`
application (our own, with an embedded free DejaVu-derived font and
espeak/MBROLA-generated announcements), our scripts, and build glue. It contains
**no Anyka vendor libraries, no flash dumps, and no decompiled vendor code.**

The proprietary Anyka SDK blobs that `ipcd` links against are **not shipped**.
You extract them from **your own camera's flash dump** at build time:

```sh
scripts/extract-vendor-blobs.sh my-camera-dump.bin
```

This populates `package/anyka-libs/lib/` locally (git-ignored). Nothing
copyrighted is ever committed or distributed.

## Install & update (summary)

- **First install (from stock firmware):** put the `wifitest/` folder from
  `gc3-fullfw-installer.zip` on a FAT32 SD card, set your Wi-Fi in
  `settings.txt`, insert and power on. The vendor libraries are extracted from
  your own camera; nothing proprietary is shipped. See `docs/INSTALL.md`.
- **Update (already on GC3-FullFW):** download `update.gc3fw` and either copy it
  to the SD card root and power-cycle, **or** upload it on the web UI Config page.
  Its sha256 is verified before flashing; only the ROOTFS is reflashed and your
  settings are kept. See `docs/UPDATE.md`.

Developers building from source: see `docs/02-building.md` and `RELEASING.md`.

## Credits & licence

MIT (see `LICENSE`). The install card and `ipcd` patches derive from LarzVader's
gncc-gt1-pro-rtsp / gncc-gc3-rtsp (MIT); built on akost-firmware (Michel Ostojski,
MIT) and ipcd (medevil, MIT). Bundled third-party software: see `THIRD-PARTY.md`.
Anyka vendor libraries are never shipped — they are extracted from your own camera.
