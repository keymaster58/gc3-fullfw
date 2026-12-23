# Installing GC3-FullFW (first time, from stock firmware)

This converts a **stock** GNCC GC3 to GC3-FullFW over the stock firmware's
factory `wifitest` hook. It is copyright-clean: the card carries only free
software; the Anyka vendor libraries/modules are read from your own camera's
flash during the install and are never redistributed.

## You need

- A GNCC GC3 (Anyka AK3918EV330, SC2331) **on its stock firmware**. If it
  already runs GC3-FullFW, this is the wrong guide — use
  [UPDATE.md](UPDATE.md) instead.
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
   means our installer is in control — you can always tell the two apart:
   - **white, slow blink** — installer working (checks, backup, config); camera not yet changed.
   - **red/white, fast alternating** — writing the flash; **do not cut power**.
   - **white, steady** — success; the camera reboots into GC3-FullFW (~1–2 min).
   - **white, fast strobe** — stopped, nothing changed; see `RESULT.txt`.
   - **plain red blinking, no white** — still the stock firmware (e.g. not
     connected); the installer has not taken over.
4. After it reboots, remove the card. Find the camera on your network (it joins
   the Wi-Fi from `settings.txt`; look for `gc3` in your router) and open it:
   - Web: `http://CAMERA-ADDRESS/`
   - RTSP: `rtsp://USER:PASS@CAMERA-ADDRESS:554/main` (and `/sub`)
   - ONVIF: `http://CAMERA-ADDRESS/onvif/device_service`
   - SSH: `ssh root@CAMERA-ADDRESS`

   The login is `RTSP_USER` / `RTSP_PASSWORD` (see `CAMERA-ACCESS-<id>.txt`).

## What it changes

Flashes only **KERNEL** (mtd4) and the free **ROOTFS** (mtd5). The stock **APP**
partition (mtd7) is left in place — it keeps serving Anyka's vendor libraries at
runtime. Two vendor files from the stock ROOTFS (`cfg80211.ko`, the SC2331 ISP
tuning) are copied into **CONFIG** (mtd6). Your Wi-Fi/login live in CONFIG too.

## Safety net

- Nothing is flashed until the checks pass; on any error the camera is left on
  stock and `RESULT.txt` says why.
- Before flashing, the current KERNEL, ROOTFS and APP are backed up to
  `wifitest/backup-<id>/` on the card.
- `install.log` on the card has the full log.

## Recovery

Restore the original 8 MB stock dump (U-Boot / programmer). The APP partition
was never changed; the pre-flash KERNEL/ROOTFS/APP images are in
`wifitest/backup-<id>/`. See [03-flashing-and-recovery.md](03-flashing-and-recovery.md).

## First-boot setup AP

If you left `WIFI_SSID` blank, on first boot the camera raises an open Wi-Fi
**`GC3-FULLFW-xxxx`** (xxxx = last 4 of its MAC), hands out DHCP on
`10.1.8.0/24`, and serves a portal at `http://10.1.8.1/` where you enter your
Wi-Fi; it then reboots into station mode. See [04-wifi-portal.md](04-wifi-portal.md).
