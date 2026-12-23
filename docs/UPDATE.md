# Updating a camera that already runs GC3-FullFW

`ipcd` and the whole web UI live in the **ROOTFS** partition (the stock APP
partition is kept for the vendor libraries). Updating is a single file on an SD
card — no PC flashing tools, no U-Boot, and **your settings are preserved**
(Wi-Fi, login, extracted vendor files and the ISP tuning all live in the
untouched CONFIG partition).

Updates are **manual**: the camera is cloud-free and has no internet, so it
never pulls updates by itself. You download the new file and put it on a card.

## Normal update — the `update.gc3fw` package (the usual case)

A GC3-FullFW update is a single package file, **`update.gc3fw`** — a tar holding
the image, a `SHA256SUMS` and a `manifest` that names the target partition. The
sha256 is the end-to-end integrity check: it proves the image matches the
release, not merely that it arrived intact. Apply it either way below; both
verify the sha256 and keep your settings.

### A) Web UI (no SD juggling)

1. From the [latest release](../../releases), download **`update.gc3fw`**.
2. Camera web UI → **Config → System → Firmware update** → choose the file →
   **Update & reboot**.
3. The camera checks the sha256 **on upload** (a corrupt file is rejected right
   away, no reboot), stages the package on the SD card and reboots to flash it.

An SD card must be inserted — the package is staged there and flashed at boot,
before the watchdog is armed (the safe path).

### B) SD card

1. Download **`update.gc3fw`**.
2. Copy it to the **root** of a FAT32 SD card (the card root, **not** the
   `wifitest/` folder).
3. Insert the card, power-cycle the camera.

### What happens at boot

Before `ipcd` starts (watchdog not yet armed), `S05autoupdate`:
- unpacks the package in RAM and runs `sha256sum -c` — a mismatch is rejected
  (package renamed `update.gc3fw.bad`, nothing flashed),
- reads the `manifest` target (rootfs / app / full),
- for a ROOTFS target: saves the current ROOTFS to `rootfs-backup.bin`, then
  flashes **only mtd5** from a RAM chroot (nothing reads the live rootfs while it
  is rewritten) and **reads it back to verify**,
- reboots into the new firmware **only if verify passed**; the package is then
  renamed `update.gc3fw.done`. On failure `autoupdate.log` on the card says why
  and the camera stays on the old firmware.

During the flash the **white** status LED blinks (stock only blinks red), so you
can see writing is in progress — do not power off until it reboots.

For a normal (ROOTFS) update only mtd5 is written. **KERNEL, the stock APP
partition and CONFIG are untouched**, so Wi-Fi, login, `cfg80211.ko` and the ISP
tuning survive.

## Kernel change (rare)

If a release note says the **kernel** changed, a ROOTFS-only update is not
enough (kernel and module `vermagic` must match). Use the full installer card
from that release instead (re-run the first-install flow), or a dedicated
kernel+rootfs image if the release provides one.

## Recovery

A failed write never reboots into a bad image. To roll back, restore
`rootfs-backup.bin` (left on the card) via the U-Boot SD method
([03-flashing-and-recovery.md](03-flashing-and-recovery.md)), or re-run the
installer card.

## Files (all at the SD card root)

| File | What it is | Use |
| --- | --- | --- |
| `update.gc3fw` | signed package (image + sha256 + target) | **the normal update** — SD or web UI |
| `root.sqsh4` (+ `.md5`) | bare ROOTFS image | legacy / manual fallback (mtd5) |
| `app.sqsh4` | bare APP image | not used by GC3-FullFW (stock APP is kept) |
| `autoupdate-full.bin` | KERNEL+ROOTFS+APP | full reinstall / kernel change |

The bare-image files are still recognised as a recovery fallback, but the signed
`update.gc3fw` package is the recommended path (end-to-end sha256, one file for
SD and web).

## Building an update package (maintainers)

```sh
# wrap a built image into a signed package:
installer/make-update-package.sh <image> rootfs <version> dist/update.gc3fw
```

`make-update-package.sh` adds the `manifest` and `SHA256SUMS`.
`installer/make-rootfs-update.sh` still produces a bare `root.sqsh4` + `.md5` for
the legacy path. See [RELEASING.md](../RELEASING.md).
