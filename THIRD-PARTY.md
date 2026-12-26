# Third-party software — GC3-FullFW

The work in this project (installer, board and init scripts, ipcd, patches,
documentation) is MIT — see `LICENSE`. The installer and ipcd patches derive from LarzVader's gncc-gt1-pro-rtsp / gncc-gc3-rtsp (MIT). This is a GC3 edition built on
[akost-firmware](https://github.com/michelostojski/akost-firmware) by Michel
Ostojski (MIT), itself derived from medevil's ipcd and the LarzVader GNCC RTSP
work; see `RELEASE-NOTES.md`.

The firmware and the install card also contain free software by others. Their
licence texts are in `installer/licenses/`. Each release ships a source bundle
`gc3-fullfw-sources-<version>.tar` (built by `installer/make-sources.sh`)
with the complete corresponding source for the GPL/LGPL components below.
uClibc-ng, libgcc, libatomic and `librt.so` come as binaries from the Tuya BSP
toolchain; their source is linked below. On AV130 the image also ships two
unmodified mainline Linux USB modules (`usbcore.ko`, `usb-common.ko`, GPL-2.0)
from the camera's own kernel version (CIP 4.4.302-cip94); their corresponding
source is the official CIP kernel release, linked in the table below.

## In the firmware the camera runs

| Component | Version | Licence | Source |
| --- | --- | --- | --- |
| Linux kernel (EV330) | 4.4.192, Anyka/Tuya vendor tree | GPL-2.0 | `linux-ak-4.4.192.tar.gz` in the source bundle, from the [Tuya BSP](https://github.com/tuya/tuya-bsp-gpl-public-components) |
| Linux USB modules (AV130 only): `usbcore.ko`, `usb-common.ko` | from kernel 4.4.302-cip94 (CIP stable) | GPL-2.0 | official CIP release [`linux-cip-4.4.302-cip94.tar.xz`](https://cdn.kernel.org/pub/linux/kernel/projects/cip/4.4/linux-cip-4.4.302-cip94.tar.xz) on kernel.org; git tag `v4.4.302-cip94` in [linux-cip](https://git.kernel.org/pub/scm/linux/kernel/git/cip/linux-cip.git/) |
| BusyBox | 1.37.0 | GPL-2.0 | source bundle, `buildroot-packages/busybox-*` |
| Dropbear | 2026.93 (libtommath/libtomcrypt inside) | MIT; libtom parts public domain / Unlicense | source bundle, `buildroot-packages/dropbear-*` |
| uClibc-ng | 1.0.28 | LGPL-2.1 | binary from the Tuya BSP toolchain; source at [uclibc-ng.org](https://uclibc-ng.org/) |
| libgcc, libatomic | GCC 4.9.4 | GPL-3.0 with GCC Runtime Library Exception | Tuya BSP toolchain; source at [gcc.gnu.org](https://gcc.gnu.org/) |
| `librt.so` | Tuya BSP toolchain | binary from the toolchain | not the POSIX librt; source with the toolchain |
| Buildroot skeleton | `inittab`, `fstab`, `rcS`, `rcK`, generic init scripts | GPL-2.0-or-later | [buildroot.org](https://buildroot.org/) |
| ipcd | this project's fork | MIT | source bundle, `ipcd/`; this repo `package/ipcd/local-src` |
| Mbed TLS | 3.6 LTS | Apache-2.0 | [github.com/Mbed-TLS/mbedtls](https://github.com/Mbed-TLS/mbedtls); ipcd's TLS client (Telegram etc.) links it statically |
| CA root bundle | Mozilla CA set (via `ca-certificates`) | MPL-2.0 | shipped as `/etc/ssl/certs/ca-certificates.crt`; used to verify TLS peers |
| mpegts.js | 1.7.x | Apache-2.0 | NOT shipped — the Recordings page loads it from a public CDN to play `.ts` clips in-browser; download + VLC work without it |

## In the install card

| Component | Version | Licence | Source |
| --- | --- | --- | --- |
| BusyBox, static | 1.36.1, `installer/busybox-src/busybox-1.36.1.config` | GPL-2.0 | `installer/busybox-src/` (config + rebuild notes); upstream 1.36.1 |
| mtdflash | this project | MIT | this repo, `src/mtdflash` |

## NOT in the package — comes from your own camera

These files are proprietary to Anyka and are **never** shipped. The installer
reads them from the camera's own flash during install and the firmware loads
them at runtime (the stock APP partition stays in place at `/usr`):

- Anyka media libraries: `libplat_*.so`, `libmpi_*.so`, `libak*.so`, `libapp_*.so`
- the kernel modules in `/usr/modules/*.ko`
- the vendor `cfg80211.ko` (stored gzip-compressed in the CONFIG partition)
- the proprietary sensor/ISP tuning: `isp_sc2331_mipi_2lane_h3b_15fps.conf`
  (EV330) or `isp_gc20c3_040203.conf` (AV130)

hostapd, wpa_supplicant and udhcpd are likewise used from the stock APP
partition on the camera and are not redistributed here.

## Built on

- [gncc-gc3-rtsp](https://github.com/LarzVader/gncc-gc3-rtsp) and
  [gncc-gt1-pro-rtsp](https://github.com/LarzVader/gncc-gt1-pro-rtsp) by LarzVader, MIT:
  the GC3 install card and the `ipcd` patches are derived from these (the
  `wifitest` first-install flow, `settings.txt`, the credential/backup logic and
  the source-bundle scripts follow their design).
- [akost-firmware](https://github.com/michelostojski/akost-firmware), MIT.
- [ipcd](https://github.com/medevil84/ipcd) by medevil, MIT.
- [thingino](https://github.com/themactep/thingino-firmware) — SD update convention.
- [TECKIN-TC100 Anyka hacks](https://github.com/ThatUsernameAlreadyExist/TECKIN-TC100-Anyka-AK3918-camera-hacks) — the stock firmware's SD hook.
