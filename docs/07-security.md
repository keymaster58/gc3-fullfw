# Security model & update safety

This page documents the update safety model, the board cross-flash guard, the
network-storage (FTP) risk, and the recommended hardware test flow.

## Supported boards

The GNCC GC3 ships on two internal boards. One GC3-FullFW ROOTFS serves both;
the correct `ipcd` binary is selected at boot.

| Board | SoC | Sensor | ISP tuning file | Kernel |
|-------|-----|--------|-----------------|--------|
| EV330 | Anyka AK3918EV330 | SmartSens SC2331 | `isp_sc2331_*.conf` | our custom kernel (mtd4) |
| AV130 | Anyka AK3918AV130 | GalaxyCore GC20c3 / GC2053 | `isp_gc20*.conf` | stock kernel, kept as-is |

Board detection (`/etc/gc3-board-guard.sh`, `gc3_detect_board`) uses the sensor
ISP tuning file name (the one `ipcd` actually loads) as the primary signal and
the sensor kernel module name (`sensor_sc2331*.ko` / `sensor_gc20*.ko`) as a
secondary signal. This is the same signal the SD-card installer uses.

**Behaviour on unknown or contradictory hardware:** if neither board's signal is
present, or both are, detection returns `unknown`. In that state a **full update
is refused** (a full image contains a KERNEL, which is board-specific). Board-
neutral ROOTFS/APP updates are still accepted. This is the safe direction: the
worst case is a refused full update, never a wrong-kernel flash.

## Update security model

Updates are applied at boot by `S05autoupdate`, before the watchdog is armed,
with read-back verify after every write. The 1.6.0 hardening adds, **before any
flash**:

1. **Fail-closed.** `S05autoupdate` sources `/etc/gc3-board-guard.sh`. If that
   unit is missing or does not provide all of `gc3_detect_board`,
   `gc3_board_allow`, `gc3_manifest_check`, `gc3_tar_safe`, then **every** update
   type (rootfs, app, full) is refused. There is no path that flashes without
   board + manifest validation.
2. **tar pre-scan.** Before extracting a package the tar's entry names are
   checked; anything other than the flat expected names (`manifest`,
   `SHA256SUMS`, `root.sqsh4` / `app.sqsh4` / `autoupdate-full.bin`) — a path
   with `/` or `..`, a sub-directory, a surprise file — is rejected.
3. **Integrity.** `sha256sum -c SHA256SUMS`, and the SHA list must cover the
   image that is actually flashed.
4. **Manifest validation.** Only the expected keys, no duplicates, `format=1`,
   `image=` matches the target, no stray/symlink/directory entries.
5. **Cross-flash guard.** A `full` image's `board=` tag must match the detected
   hardware; `full` with no tag, `any`, or on unknown hardware is refused.
   ROOTFS/APP are board-neutral (`board=any`).
6. **Magic + size** checks per partition, as before.

A rejected image is renamed `.bad` and nothing is written. Recovery (U-Boot SD
method, and the ROOTFS backup saved before a rootfs flash) is unchanged.

## Network storage (FTP) — residual risk

Recordings are mirrored to a network share over **plain FTP**:

- **FTP is unencrypted.** Credentials and video travel in clear text — use it
  only on a trusted LAN. FTPS/SFTP is not implemented.
- **The FTP password is stored in clear text** in `ipcd.conf` on the CONFIG
  partition, exactly like the Wi-Fi and MQTT passwords. Anyone with root/flash
  access to the camera can read it. Use a dedicated, least-privilege FTP account
  on the NAS, scoped to the upload folder.
- Config values (host/user/password/folder) are sanitised (control characters,
  including CR/LF, are stripped) so they cannot inject FTP commands, and every
  `/api` string field is JSON-escaped.
- Uploads run on **finalized files only** (20 s idle window); a half-written
  clip is never uploaded, and a failed upload is retried on the next scan.

## CI is not a flash test

`.github/workflows/ci.yml` runs host-side checks only — ShellCheck, the board/
manifest/fail-closed/JSON/TS-mux unit tests — with **no vendor SDK, no
cross-compile, and no real flashing**. Passing CI does **not** prove a build
boots or flashes on real hardware. The full cross-compile (needs the Anyka
vendor SDK) and the on-camera flash test are done before every release.

## Recommended test flow (per board)

For **both** EV330 and AV130, after building a release:

1. Flash via the SD installer (fresh install) or `update.gc3fw` (running camera).
2. Confirm the camera boots, RTSP + the web UI come up, and the Stats page shows
   the expected version.
3. Motion + continuous recording: verify clips land in `rec/cont` and
   `rec/motion`, play in the browser, and download.
4. If using NAS: verify uploads reach `<dir>/cont` and `<dir>/motion` and the
   Rec page shows "reachable".
5. **Cross-flash check (full updates only):** confirm a `full` package built for
   EV330 is *refused* on an AV130 (and vice-versa) — see `autoupdate.log` on the
   SD card for the guard decision.
