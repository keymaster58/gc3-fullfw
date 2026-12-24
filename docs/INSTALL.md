# Installing GC3-FullFW (first time, from stock firmware)

This converts a **stock** GNCC GC3 to GC3-FullFW over the stock firmware's
factory `wifitest` hook. It is copyright-clean: the card carries only free
software; the Anyka vendor libraries/modules are read from your own camera's
flash during the install and are never redistributed.

The GC3 ships with more than one internal board. One card handles all of them —
the installer detects the hardware and installs the right way; you don't need to
know which board is inside:

- **AK3918EV330 board** — flashes KERNEL **and** ROOTFS.
- **AK3918AV130 board** — flashes **ROOTFS only** and keeps the camera's own
  stock kernel (its 4.4 kernel already boots our rootfs). The shipped kernel is
  never written to an AV130.

## You need

- A GNCC **GC3** **on its stock firmware** (check the FCC ID on the label — see
  [06-supported-cameras.md](06-supported-cameras.md)). If it already runs
  GC3-FullFW, this is the wrong guide — use [UPDATE.md](UPDATE.md) instead.
- A microSD card (FAT32).
- `gc3-fullfw-installer.zip` from the [latest release](../../releases).

> If the camera previously ran another custom firmware, restore the original
> 8 MB stock dump first (U-Boot / programmer). The `wifitest` hook only exists
> in the stock firmware.

## Prepare the card

1. Format the SD card as **FAT32**, one primary partition.
2. Unzip `gc3-fullfw-installer.zip` and copy the whole **`wifitest/`** folder to
   the **root** of the card, so the paths are `wifitest/wifi_test.sh`,
   `wifitest/install.sh`, etc.
3. Open `wifitest/settings.txt` and set at least your Wi-Fi:
   - `WIFI_SSID` / `WIFI_PASSWORD` — a 2.4 GHz WPA2 network. Leave blank to set
     Wi-Fi later via the first-boot setup AP.
   - `RTSP_USER` / `RTSP_PASSWORD` — one login for web UI, RTSP **and** ONVIF.
     Leave the password blank and a random one is generated and written to
     `CAMERA-ACCESS-<id>.txt` on the card.
   - `ROOT_PASSWORD` — the SSH password (blank = random, also in that file).
   - `NTP_SERVER` — optional; the camera has no internet, so without one its
     clock stays wrong (this does not affect video).

## Install

1. Power the camera **off**, insert the card.
2. Power **on**. The stock firmware runs the installer automatically.
3. Watch the LED. The stock firmware only ever blinks **red**, so any **white**
   means our installer is in control:
   - **white, slow blink** — installer working (checks, backup, config); camera not yet changed.
   - **fast blinking (white / red-white)** — **writing the flash; do not cut power.**
     The flash tool drives the LEDs itself during the write, so this looks fast
     and strobe-like and can resemble the error pattern below — **don't judge it
     by the LED.** The write takes up to ~30 s.
   - **white, steady, then the camera reboots** (~1–2 min) — **success.**
   - **plain red blinking, no white** — still the stock firmware (e.g. not
     connected); the installer never took over.

   Because the "writing" and "error" blink look alike, the reliable signal is
   what happens **after**: a **reboot into GC3-FullFW means success**. If instead
   the camera just sits there and never reboots, the install stopped — pull the
   card and read **`RESULT.txt`** / **`install.log`** on it (a success leaves
   `install.log` ending in `install complete; rebooting` and writes no `FAIL:`).
4. After it reboots, remove the card. Find the camera on your network (it joins
   the Wi-Fi from `settings.txt`; look for `gc3` in your router) and open it:
   - Web: `http://CAMERA-ADDRESS/`
   - RTSP: `rtsp://USER:PASS@CAMERA-ADDRESS:8554/main` (and `/sub`)
   - ONVIF: `http://CAMERA-ADDRESS/onvif/device_service`
   - SSH: `ssh root@CAMERA-ADDRESS`

   The login is `RTSP_USER` / `RTSP_PASSWORD` (see `CAMERA-ACCESS-<id>.txt`).

## What it changes

Depends on the board (auto-detected):

- **EV330 board** — flashes **KERNEL** (mtd4) and the free **ROOTFS** (mtd5).
- **AV130 board** — flashes **ROOTFS** (mtd5) only; the stock **KERNEL** (mtd4)
  is kept.

On **both**, the stock **APP** partition (mtd7) is left in place — it keeps
serving Anyka's vendor libraries and kernel modules at runtime. The vendor files
that live in the stock ROOTFS and are needed after it is replaced — `cfg80211.ko`
and the proprietary ISP tuning for your sensor (`isp_sc2331…` on an EV330,
`isp_gc20c3…` on GC3) — are copied into **CONFIG** (mtd6) during the install, so
nothing proprietary is shipped in the image. Your Wi-Fi/login live in CONFIG too.

## Safety net

- Nothing is flashed until the checks pass; on any error the camera is left on
  stock and `RESULT.txt` says why.
- Before flashing, the current KERNEL, ROOTFS and APP are backed up to
  `wifitest/backup-<id>/` on the card.
- `install.log` on the card has the full log.

## Going back to stock

The installer saved your camera's own stock **KERNEL**, **ROOTFS** and **APP**
to `wifitest/backup-<id>/` on the card before flashing. You only need to put
back what was actually changed:

- **AV130 board** — only **ROOTFS** (mtd5) was written. Flashing the stock
  `backup-<id>/rootfs.bin` back (the kernel and APP are already stock) returns
  the camera to factory. The easiest way is the SD **autoupdate** with a
  stock-ROOTFS `update.gc3fw` package (no reset button, no PC) — see
  [03-flashing-and-recovery.md](03-flashing-and-recovery.md).
- **EV330 board** — **KERNEL** and **ROOTFS** were written; restore both from
  the backup via the U-Boot SD method.

Full details, both methods, and the board-specific flash offsets are in
[03-flashing-and-recovery.md](03-flashing-and-recovery.md).

## First-boot setup AP

If you left `WIFI_SSID` blank, on first boot the camera raises an open Wi-Fi
**`GC3-FULLFW-xxxx`** (xxxx = last 4 of its MAC), hands out DHCP on
`10.1.8.0/24`, and serves a portal at `http://10.1.8.1/` where you enter your
Wi-Fi; it then reboots into station mode. See [04-wifi-portal.md](04-wifi-portal.md).
