# GC3-FullFW — release notes

**Version:** 1.0-gc3-fullfw (ipcd `1.0-gc3-fullfw`)
**Target:** GNCC GC3 / Anyka AK3918EV330 (ANYKAH3B board, SmartSens SC2331)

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
- **Web UI:** wifi setup/captive portal, live stats, capture config, image,
  privacy, motion, OSD, talk, auth — plus a **System** panel: reboot, config
  backup/restore, and **web firmware update** (staged to SD, flashed on boot
  with read-back verify).
- **MQTT:** Home-Assistant auto-discovery for a motion sensor and an arm switch.
- **Safe flashing:** `mtdflash` writes with read-back verify and feeds the
  watchdog; `S05autoupdate` applies `autoupdate-full.bin` / `app.sqsh4` at boot
  before the watchdog is armed.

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

## Build & install (summary)

1. Take an 8 MB flash dump of your camera (see `docs/01-flash-layout-and-backup.md`).
2. `scripts/extract-vendor-blobs.sh <dump.bin>`
3. Build with Buildroot (see `docs/02-building.md`).
4. First install via the U-Boot SD method; later updates via
   `autoupdate-full.bin` on a FAT32 card (see `docs/03-flashing-and-recovery.md`),
   or via the web UI → System → Firmware update.
