# GC3-FullFW — open firmware for the GNCC GC3

A **complete, self-contained replacement firmware** for the **GNCC GC3** indoor
IP camera (Anyka AK39xx) — a full firmware image (kernel + root filesystem),
**not a patch, script or add-on** bolted onto the stock firmware. It replaces
the vendor's cloud stack outright: everything runs on the camera — **no cloud,
no vendor app, no account** — and it works **without an SD card** (fonts, sounds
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

> **Hard to brick — recovery doesn't depend on this firmware working.**
> Flashing **never touches the bootloader**. The stock Anyka U-Boot stays in
> place, and it has its own SD-card updater that runs *before* Linux — so even
> if a flash is interrupted or the root filesystem is unbootable, you can always
> reflash from a FAT32 card with the reset button: no serial console and no SPI
> programmer needed. The only genuinely unrecoverable action is overwriting
> U-Boot itself, and **nothing in this firmware or installer ever writes it.**
>
> It is not risk-*free*: installing does write raw SPI flash on a camera you own,
> there's no warranty, and the installer keeps a full stock backup for exactly
> this reason — keep it. The safe path and every recovery route are in
> [docs/INSTALL.md](docs/INSTALL.md) and
> [docs/03-flashing-and-recovery.md](docs/03-flashing-and-recovery.md).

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
  event, webhook, MQTT state, SD snapshot, **Telegram photo** (over TLS),
  **spoken announcement** (6 languages). Suppressed around the day/night switch.
- **Recording:** motion-triggered **clips to the SD card** (`.ts`, 1080p) with
  pre/post-roll, auto-rotation, a web player + file manager, and SD hotplug.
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

Updates are board-checked and validated before any write: a full (kernel) image
is EV330-only and refused on an AV130 (even if mislabelled), a bare full image
without a validated package is refused, packages are structurally validated, and
if the guard is ever missing the updater fails closed (refuses every update).
Network storage uses plain FTP (LAN-only; the FTP password is stored in clear
text like the Wi-Fi/MQTT ones). See **[docs/07-security.md](docs/07-security.md)**.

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
