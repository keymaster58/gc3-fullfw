# Updating a camera that already runs GC3-FullFW

`ipcd` and the whole web UI live in the **ROOTFS** partition (the stock APP
partition is kept for the vendor libraries). Updating is a single file on an SD
card — no PC flashing tools, no U-Boot, and **your settings are preserved**
(Wi-Fi, login, extracted vendor files and the ISP tuning all live in the
untouched CONFIG partition).

Updates are **manual**: the camera is cloud-free and has no internet, so it
never pulls updates by itself. You download the new file and put it on a card.

## Normal update (new web UI / ipcd — the usual case)

1. From the [latest release](../../releases), download **`root.sqsh4`** and, if
   present, **`root.sqsh4.md5`**.
2. Copy both to the **root** of a FAT32 SD card — the card root, **not** the
   `wifitest/` folder.
3. Insert the card, power-cycle the camera.
4. At boot, *before* `ipcd` starts (so the watchdog is not armed),
   `S05autoupdate` runs:
   - verifies the squashfs magic, the size (≤ 0x198000) and the md5,
   - saves the current ROOTFS to `rootfs-backup.bin` on the card,
   - flashes **only mtd5** from a RAM chroot (nothing reads the live rootfs
     while it is rewritten) and **reads it back to verify**,
   - reboots into the new firmware only if verify passed.
5. Remove the card. On success the file is renamed `root.sqsh4.done`; on failure
   `root.sqsh4.bad`, and `autoupdate.log` on the card says why (the camera then
   stays on the old firmware).

Only mtd5 is written. **KERNEL, the stock APP partition and CONFIG are
untouched**, so Wi-Fi, login, `cfg80211.ko` and the ISP tuning survive.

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

## Which update file does what (all at the SD card root)

| File (+ `.md5`) | Flashes | Use |
| --- | --- | --- |
| `root.sqsh4` | ROOTFS (mtd5) only | the normal GC3-FullFW update |
| `app.sqsh4` | APP (mtd7) only | not used by GC3-FullFW (stock APP is kept) |
| `autoupdate-full.bin` | KERNEL+ROOTFS+APP | full reinstall (also overwrites the stock APP) |

## Building the update file (maintainers)

`installer/make-rootfs-update.sh` takes the Buildroot `rootfs.squashfs` and
writes `root.sqsh4` + `root.sqsh4.md5` ready for the SD card / a release. See
[RELEASING.md](../RELEASING.md).
