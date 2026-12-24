# GC3-FullFW — open firmware for the GNCC GC3

A complete, cloud-free replacement firmware for the **GNCC GC3** indoor IP
camera (Anyka AK39xx). Everything runs on the camera — **no cloud, no vendor
app, no account** — and the firmware works **without an SD card** (fonts, sounds
and the web UI are embedded in the daemon).

**Does it run on my camera?** The GC3 is sold under one name but ships with more
than one internal board. Don't worry about which — the firmware auto-detects it.
Just check the **FCC ID** on the label (underside of the camera); if it's one of
these, GC3-FullFW runs on it:

| FCC ID | |
| --- | --- |
| `2A24P-GC1` | GNCC GC3 |
| `2A3PR-GC3` | GNCC GC3 |

See [docs/06-supported-cameras.md](docs/06-supported-cameras.md) for details.

RTSP · ONVIF (Profile S) · local web UI · two-way audio · motion detection with
zones · MQTT / Home-Assistant · burned-in OSD · privacy zones.

> **You can brick hardware.** Installing touches raw SPI flash and the vendor
> partitions. Do it only on a camera you own and are willing to lose. No
> warranty. See [docs/INSTALL.md](docs/INSTALL.md) for the safe path and the
> backup it keeps.

---

## Why this is copyright-clean

The firmware needs Anyka's proprietary media libraries and kernel modules, which
**may not be redistributed**. GC3-FullFW never ships them: the installer reads
them from **your own camera's flash** at install time and the firmware loads
them at runtime (the stock APP partition is kept in place). Everything in this
repo and in the release is free software — see [THIRD-PARTY.md](THIRD-PARTY.md)
and [`installer/licenses/`](installer/licenses).

---

## Features

- **Video:** H.264/H.265, main + sub RTSP streams, MJPEG preview, JPEG snapshot.
- **Audio:** mic in over RTSP, **two-way audio** (ONVIF RTSP backchannel *and* a
  browser push-to-talk page), speaker volume, optional AEC.
- **Motion detection:** 32×24-cell detector with **zones**, live level readout,
  per-cell noise gate, hysteresis, **arm/disarm** (web + MQTT). Actions: ONVIF
  event, webhook, MQTT state, SD snapshot, **spoken announcement** (6 languages).
- **OSD:** date/time + optional camera name, contrasting outline, position/size,
  time zone with auto-DST.
- **Privacy zones:** up to 4 masked rectangles burned into both streams.
- **ONVIF:** device/media/events, audio in + out, Synology Surveillance Station
  compatible. No fake PTZ.
- **Image / day-night:** brightness/contrast, flip/mirror, rotation, sharpening,
  IR-cut + IR LED control.
- **Management:** web UI, SSH (Dropbear), Wi-Fi station + first-boot setup AP,
  safe **SD-card self-update** of the firmware.

Full list in [RELEASE-NOTES.md](RELEASE-NOTES.md).

---

## Install (first time, from stock firmware)

Download `gc3-fullfw-installer.zip` from the [latest release](../../releases),
put the `wifitest/` folder on a FAT32 SD card, set your Wi-Fi in `settings.txt`,
insert it and power the camera on. It flashes and reboots by itself.

Full walk-through, LED codes and recovery: **[docs/INSTALL.md](docs/INSTALL.md)**.

## Update (a camera already running GC3-FullFW)

Download **`update.gc3fw`** from the release and either copy it to the **root**
of a FAT32 SD card and power-cycle, **or** upload it on the web UI
(**Config → System → Firmware update**). The package carries the image, its
sha256 and the target partition; the camera verifies the sha256, flashes only
its ROOTFS with read-back verify, keeps your settings, and reboots. The running
version is shown on the web UI **Stats** page.

Full details: **[docs/UPDATE.md](docs/UPDATE.md)**.

## Home Assistant

Over MQTT the camera appears as a full Home Assistant **device** via
auto-discovery — motion sensor, arm/voice/OSD switches, a motion-threshold
number, day/night and language selects, Wi-Fi/uptime/firmware sensors and a
reboot button, with proper online/offline availability. Video and motion events
also work through Home Assistant's ONVIF integration. See
**[docs/HOMEASSISTANT.md](docs/HOMEASSISTANT.md)**.

---

## Repository layout

| Path | What |
| --- | --- |
| `package/ipcd/local-src/` | `ipcd` — the camera daemon (RTSP/ONVIF/web), our source |
| `board/anyka/` | Buildroot board support, init overlay, `mtdflash.c`, post-build |
| `configs/` | Buildroot defconfig(s) |
| `installer/` | the SD install card, licences, source-bundle + update scripts |
| `docs/` | install, update, flash layout, building, recovery, troubleshooting |

## Build from source

See [docs/02-building.md](docs/02-building.md) (Buildroot external tree) and
[installer/README.md](installer/README.md) for how the install card is made.
Cutting a release: [RELEASING.md](RELEASING.md).

## Licence & credits

This project is **MIT** (see [LICENSE](LICENSE)). The install card and the
`ipcd` patches derive from LarzVader's
[gncc-gt1-pro-rtsp](https://github.com/LarzVader/gncc-gt1-pro-rtsp) /
[gncc-gc3-rtsp](https://github.com/LarzVader/gncc-gc3-rtsp) (MIT); the firmware
builds on [akost-firmware](https://github.com/michelostojski/akost-firmware) by
Michel Ostojski (MIT) and [`ipcd`](https://github.com/medevil84/ipcd) by medevil
(MIT); the SD-update convention follows
[thingino](https://github.com/themactep/thingino-firmware).
Bundled third-party software and its licences/sources are listed in
[THIRD-PARTY.md](THIRD-PARTY.md).
