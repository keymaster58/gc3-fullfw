# GC3-FullFW — release notes

**Version:** 1.7.0-gc3-fullfw (ipcd `1.7.0-gc3-fullfw`)

## New in 1.7.0 — motion time schedule

- **Time schedule for motion actions:** a new option on the Motion page restricts
  when motion *acts* (ONVIF events, webhook, MQTT, snapshot, Telegram, voice and
  recording) to a daily time window and a chosen set of weekdays. Outside the
  window, detection keeps running (the live level still updates) but no actions
  fire — the same gate as the existing arm/disarm switch, added on top of it.
- The window is a **From/To** time; set **To ≤ From** for an overnight window
  (e.g. 22:00→06:00). Leaving all weekdays unchecked means every day. All times
  are the camera's local time. The page shows whether the schedule is active
  right now.
- A motion event that started inside the window always gets its matching "off"
  (recording/notification is never left half-open if the window ends mid-event).
- Settings persist (`mo_sched_*` in the config) and are exposed on `/api/motion`.

## New in 1.6.0 — continuous recording + network storage

- **Continuous recording to SD:** a new mode records the whole timeline in
  rotating MPEG-TS segments (segment length configurable, default 5 min),
  independently of motion. Motion clips can run at the same time — the two use
  the same video/audio feed, each in its own file. Segments carry the AAC audio
  track too. Oldest files (clips and segments together, by age) are rotated out
  to keep the card from filling.
- **Network storage (FTP upload):** finalized clips and segments are mirrored to
  an FTP share by a background uploader. Motion clips and continuous segments can
  be uploaded independently. Recording always goes to the SD card first, so the
  SD buffers everything while the share is offline and uploads catch up once it
  is reachable again — nothing is lost to a NAS outage.
  *Why upload and not a mount:* the GC3 (AV130) stock kernel has no NFS/CIFS
  support and cannot be changed, so a userspace FTP uploader is the portable way
  that works on both boards without kernel modules.
- **Rec page:** a continuous-recording toggle + segment length, and a Network
  storage section (server, port, user, password, remote folder, and separate
  "upload motion / upload continuous" switches) with a live reachable/uploaded
  status. The password is write-only (never sent back to the browser).
- **Separate folders for the two kinds of recording:** continuous segments go to
  `cont/` and motion clips to `motion/`, both on the SD card
  (`/tmp/sd/rec/cont`, `/tmp/sd/rec/motion`) and under the remote folder on the
  NAS (`<dir>/cont`, `<dir>/motion`). The Rec page lists the two in separate
  "Continuous" and "Motion" sections.

### Hardening in 1.6.0

- **`full` updates are EV330-only (brick-proofing):** a full image contains the
  EV330 kernel and there is no AV130 full image. The guard accepts `full` only
  when tagged `ev330` *and* running on EV330 hardware; `full` tagged `av130`,
  `any` or empty is refused outright — so a hand-edited manifest can't label an
  EV330 full as `av130` and brick an AV130. `make-update-package.sh` likewise
  refuses to build anything but `full`+`ev330` and `rootfs`/`app`+`any`. A bare
  `autoupdate-full.bin` without a validated package is refused entirely; AV130s
  are updated with a board-neutral `rootfs` package (kernel untouched).
- **Update cross-flash guard:** the boot-time updater (`S05autoupdate`) now
  refuses a `full` image whose board tag does not match the camera's detected
  board — the EV330 kernel can no longer be written to an AV130.
  Packages are also validated structurally (expected keys only, no duplicates,
  `image=` matches the target, no stray files, and SHA256SUMS covers the image
  that is actually flashed). The board detection reuses the installer's signal.
- **FTP config input is sanitised** at the source: control characters (CR/LF
  included) are stripped from host/user/password/folder, so a value can neither
  inject extra FTP commands nor break the status JSON.
- **JSON API hardening:** every `/api` field that can hold user-entered text
  (camera name, webhook, MQTT fields, Telegram caption, OSD name, NAS host/user/
  folder/status, Wi-Fi SSID, account name) is now JSON-escaped.

### Residual risks (by design, documented)

- **NAS over FTP is plaintext.** Credentials and data travel unencrypted — use
  it only on a trusted LAN. FTPS/SFTP is not implemented yet.
- **The FTP password is stored in clear text** in `ipcd.conf` on the CONFIG
  partition, the same as the Wi-Fi and MQTT passwords. Anyone with root/flash
  access to the camera can read it. Use a dedicated, least-privilege FTP account
  on the NAS.
- **Upload runs on finalized files only**, detected by a 20 s idle (mtime)
  window, so the NAS never receives a half-written clip; a clip is re-tried on
  the next scan until it uploads.

## New in 1.5.0 — audio in recordings

- **AAC audio track in motion clips:** the camera's microphone is encoded a
  second time as AAC-LC (8 kHz mono) and muxed into the `.ts` alongside the
  1080p video, so clips now have sound. A single internal pump owns the mic and
  feeds both the existing G.711 stream (RTSP / two-way audio, unchanged) and the
  new AAC encoder — the two never contend for the single-consumer mic.
- **Correct A/V sync:** the muxer now stamps each access unit with an explicit
  90 kHz PTS taken from a capture clock, so audio and video stay aligned
  regardless of frame rate, pre-roll or dropped frames.
- **Toggle + status:** an "Record audio" switch on the Rec page (on by default).
  The pre-roll stays silent; sound begins at the motion event so the mic only
  runs during active recording. The SD status line shows 🔊 / 🔇 whether the
  audio encoder is actually running.
- **Fail-safe:** if the SoC refuses a second audio encoder, recording silently
  falls back to the known-good video-only clip — nothing is lost.

## New in 1.4.0 — motion recording to SD

- **Motion-triggered clips to the SD card** as MPEG-TS (`.ts`): the main 1080p
  stream is recorded with configurable pre-roll (default 5 s) and post-roll
  (default 15 s) around each motion event. A dedicated writer thread keeps SD
  I/O off the capture path; the pre-roll comes from an in-RAM ring buffer.
- **Recordings page** (new "Rec" tab): enable/pre/post settings, an in-browser
  player (MPEG-TS via mpegts.js), and a file manager to play, download and
  delete clips. Shows live SD status and free space.
- **Automatic rotation:** the oldest clips are deleted to keep ≥ 50 MB free.
- **SD robustness:** a write failure (card full or pulled mid-clip) closes the
  clip cleanly and discards an unusable (too-small) file; a clip is never
  started below 8 MB free. SD presence is detected read-only (no extra writes).
- **SD hotplug:** the card can be swapped at runtime — a monitor mounts it on
  insertion and unmounts the stale mount on removal, no reboot needed.

## New in 1.3.0 — TLS, Telegram, DNS, fewer false motion events

## New in 1.3.0 — TLS, Telegram, DNS, fewer false motion events

- **TLS client (Mbed TLS):** ipcd can now make verified HTTPS/TLS connections,
  with the Mozilla CA root bundle shipped at `/etc/ssl/certs/ca-certificates.crt`.
  Foundation for Telegram and, later, e-mail / HTTPS webhooks / MQTTS.
- **Telegram motion alerts:** a new motion action sends a snapshot to a Telegram
  chat on motion start (Motion page → *Telegram*: bot token + chat id). Throttled
  to one photo per 30 s.
- **DHCP DNS / default route fix:** `udhcpc` now runs with a script
  (`/etc/udhcpc.script`) that writes the DHCP-provided resolver to
  `/etc/resolv.conf` and sets the default route. Before this the camera could
  reach local IPs but not resolve external names (so TLS targets failed).
- **ROOTFS is now XZ-compressed**, which freed the room for the above. Mounts on
  both boards (the AV130 stock firmware is itself XZ).
- **No more false motion at the day/night switch:** motion detection is blinded
  for a few seconds around the IR-cut/LED transition, whose whole-frame change
  used to register as motion.

## Fixes in 1.2.4 — Home Assistant / MQTT

## Fixes in 1.2.4 — Home Assistant / MQTT

- **Motion level always 0 in HA:** the `motion_level` sensor was sampled by the
  ~30 s MQTT heartbeat while the detector polls every 200 ms, so the reading
  almost always caught the resting value 0. The sensor now reports the peak
  level since the last heartbeat, so it reflects recent activity.
- **Threshold change in the web UI not reflected in HA:** the retained state
  topics (incl. `md_threshold/state`) were published only on connect. They are
  now re-published on every heartbeat, so a threshold edited in the web UI
  reaches Home Assistant within one heartbeat instead of only on reconnect.
- The ipcd version string is now `1.2.4-gc3-fullfw`, so the firmware version
  shown in Home Assistant (device info) and ONVIF matches the release — handy
  for confirming the update took.

## Fixes in 1.2.3 — source-audit hardening

An external static analysis of ipcd was independently verified against the
source; confirmed issues fixed (no feature or API changes):

- **Config persistence:** a full config rewrite no longer drops the privacy
  mask, image controls, IR soft-photosensor settings or `rtsp_udp` (saving e.g.
  credentials used to wipe them); all config writers share one lock; write
  errors keep the previous good file; `cfg_set_key` streams (no out-of-bounds
  read, no silent truncation); web-UI restore is atomic (tmp+fsync+rename).
- **HTTP:** concurrent-connection cap with 503; send timeout; MJPEG streams
  detect a vanished client and give up when no frames flow; removed an inline
  capture-restart that could overflow the connection thread's stack; corrected
  503 Content-Length; Content-Length parsing rejects negative/garbage values;
  config endpoints report a persist failure instead of a false `{"ok":true}`.
- **MQTT / motion:** client-id includes the MAC (two cameras no longer collide);
  CONNACK and PUBLISH results are checked; notifications are delivered in order
  by a single worker, so the retained motion state can't get stuck wrong.

## Fix in 1.2.2 — copyright hygiene

- **No proprietary Anyka content ships in the ROOTFS.** The EV330 ISP tuning
  (`isp_sc2331_*.conf`) is no longer bundled in `root.sqsh4`; like the GC3
  tuning it is extracted from the camera's own flash into CONFIG at install and
  loaded from there. The published image now contains only free software: our
  own code, BusyBox/Dropbear, the uClibc runtime, and the two mainline Linux
  USB modules (`usbcore`/`usb-common`, GPLv2). A `/etc/licenses.txt` documents
  this. Vendor `.so`/`.ko` and the ISP tuning stay on the camera and are read
  at runtime, never redistributed. (Cameras flashed with 1.2.x still carry a
  harmless unused copy of the EV330 tuning; updating them to 1.2.2 removes it.)

## Fix in 1.2.1

- **GC3 Wi-Fi after flashing.** The AV130 kernel is modular; its `usbcore` and
  `usb-common` (stock GPL Linux modules) lived on the stock ROOTFS that the
  install replaces, so after flashing the Wi-Fi driver could not resolve its
  USB symbols and `wlan0` never appeared. Those two modules are now shipped in
  the ROOTFS under `/lib/modules/4.4.302-cip94/` (vermagic matches the kept
  stock kernel) and `S40wifi` loads them by path before the Anyka USB host and
  Wi-Fi drivers. The EV330 board is unaffected (USB is built into its kernel; the
  path does not exist there and it falls back to modprobe as before).

**Target:** the **GNCC GC3** indoor camera. It is sold under one name but ships
with more than one internal board; the firmware handles both (identify a unit by
its FCC ID — `2A24P-GC1` or `2A3PR-GC3` — see `docs/06-supported-cameras.md`):
- Anyka **AK3918EV330** (ANYKAH3B board, SmartSens SC2331) — supported since 1.0
- Anyka **AK3918AV130** (GalaxyCore gc20c3) — **new in 1.2**

## Changes in 1.2

- **Second board supported (AK3918AV130).** One installer card now
  serves both boards: it detects the SoC+sensor and, on an AV130, flashes the
  ROOTFS only while keeping the camera's own stock 4.4 kernel and APP
  partition (which already boot a squashfs rootfs). The EV330 kernel is never
  written to an AV130 (cross-flash guard). EV330 installs are unchanged.
- **One ROOTFS, both boards.** `root.sqsh4` ships both encoder builds
  (`/bin/ipcd` for EV330, `/bin/ipcd.av130` for AV130); the init scripts detect
  the board at boot and start the right one. So `update.gc3fw` (target=rootfs)
  is board-neutral (`board=any`); KERNEL/full packages are tagged `board=ev330`
  and refused on an AV130.
- **AV130 video pipeline** brought up entirely from the stock binary (no
  guessing): stock "no pre-created DMA pool" memory model (`--no-mem-pool`,
  auto-selected on AV130), `ak_venc_open_ex` + excfg so the VI→VENC bind
  registers the channel, 16-byte bind attributes, and an IDR request after
  activation so the encoder emits the first frame. RTSP (main+sub), WebUI JPEG
  preview and ONVIF snapshot all work.
- **Clock-independent auth (both boards).** RTSP Digest now uses a monotonic
  nonce, and the ONVIF WS-Security timestamp window is skipped until the clock
  is NTP-synced — these cameras have no RTC, so a wrong wall-clock no longer
  blocks ONVIF (the SHA1 digest is still verified). Set `NTP_SERVER=` in
  `settings.txt` for a correct clock.
- **AV130 sensor/Wi-Fi bring-up** folded into the boot scripts: the
  `ak_venc_adapter` + `ak_venc_bridge` modules and the `usb-common`/`usbcore`
  modprobes the AV130 needs are loaded only when that board is present
  (no-ops on EV330).
- **RTSP latency is now tunable** (`--preroll-ms` / `RTSP_PREROLL_MS`), default
  1500 (unchanged behaviour); lower values trade jitter-buffer for latency.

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
