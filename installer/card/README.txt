===========================================================================
 GC3-FullFW  --  copyright-clean first-install card  (wifitest factory hook)
===========================================================================

WHAT THIS IS
  A microSD-card installer that converts a GNCC camera from the stock cloud
  firmware to the GC3-FullFW open firmware (RTSP / ONVIF / local web UI, no
  cloud). The GC3 ships with more than one internal board; ONE card serves all
  of them -- it detects which one it is running on and installs the right way:
    - AK3918EV330 board (SmartSens SC2331)   -> flashes KERNEL + ROOTFS
    - AK3918AV130 board (GalaxyCore gc20c3)  -> flashes ROOTFS only and keeps
             the camera's own stock kernel (its 4.4 kernel already boots our
             rootfs). The shipped kernel is never written to an AV130.

  It is COPYRIGHT-CLEAN: this card carries only free software -- the Linux
  kernel and two mainline Linux USB modules (GPL), BusyBox (GPL), Dropbear
  (MIT), our ipcd and our mtdflash. Every proprietary Anyka library/module,
  AND the proprietary ISP tuning, is read from the camera's OWN flash during
  the install and is NEVER copied onto the card or into a redistributable
  image. (See /etc/licenses.txt on the installed camera.)

HOW IT WORKS (no vendor blob ever leaves the camera)
  * The stock firmware's factory "wifitest" hook runs /wifitest/wifi_test.sh,
    which starts a static BusyBox from RAM and runs install.sh under it (so
    the install does not depend on any stock tool).
  * At that moment the stock APP partition is mounted at /usr, so all vendor
    .so libraries and kernel modules are present on the camera itself.
  * The installer flashes our free images (KERNEL + ROOTFS on EV330; ROOTFS only
    on AV130) and LEAVES THE STOCK APP PARTITION UNTOUCHED -- it keeps serving
    the vendor libraries/modules at runtime (mounted read-only at /usr).
  * The two vendor files that live in the stock ROOTFS (cfg80211.ko and the
    ISP tuning for this camera's sensor) are copied into the camera's CONFIG
    partition so the new firmware can load them.

---------------------------------------------------------------------------
BEFORE YOU START  --  the camera must be on STOCK firmware
---------------------------------------------------------------------------
  The factory "wifitest" hook only exists in the stock firmware. If your
  camera already runs GC3-FullFW/CFW, go back to stock first (see REVERT),
  then do this.

---------------------------------------------------------------------------
PREPARE THE CARD
---------------------------------------------------------------------------
  1. Format a microSD card as FAT32 (a single primary partition).
  2. Copy the whole "wifitest" folder to the ROOT of the card, so the path on
     the card is  /wifitest/wifi_test.sh , /wifitest/install.sh , etc.
  3. Open /wifitest/settings.txt:
       - set WIFI_SSID and WIFI_PASSWORD (2.4 GHz WPA2).
       - optionally set RTSP_USER / RTSP_PASSWORD (web + RTSP + ONVIF login)
         and ROOT_PASSWORD (SSH). Leave the passwords blank to get random
         ones, written to CAMERA-ACCESS-<id>.txt on the card after install.
       - optionally set NTP_SERVER (the camera has no internet).

---------------------------------------------------------------------------
INSTALL
---------------------------------------------------------------------------
  1. Power the camera OFF, insert the prepared card.
  2. Power ON. The stock firmware detects /wifitest and runs the installer.
     LED: the stock firmware only blinks RED, so any WHITE means our installer
     is running. White SLOW blink = preparing. FAST blinking (white, or
     red/white) = WRITING THE FLASH, do not unplug (~30 s). The flash tool
     drives the LEDs during the write, so this fast blink looks a lot like the
     "stopped" strobe -- do NOT judge it by the LED. The reliable sign of
     success is that the camera REBOOTS into GC3-FullFW afterwards. If it never
     reboots and just sits there, the install stopped: pull the card and read
     RESULT.txt / install.log. Plain red with no white = still stock, installer
     never started.
  3. After it reboots it is running GC3-FullFW. Remove the card. The camera joins
     the Wi-Fi from settings.txt; find "gc3" in your router, then:
       - Web:   http://CAMERA-ADDRESS/
       - RTSP:  rtsp://USER:PASS@CAMERA-ADDRESS:8554/main   (and /sub)
       - ONVIF: http://CAMERA-ADDRESS/onvif/device_service
       - SSH:   ssh root@CAMERA-ADDRESS
     All of these (except SSH) use RTSP_USER / RTSP_PASSWORD.

  If anything goes wrong the installer does NOT flash/reboot; the white LED strobes fast
  and RESULT.txt on the card explains why. The camera is then
  untouched and still on stock. Logs: /wifitest/install.log. A backup of the
  KERNEL, ROOTFS and APP partitions is saved to /wifitest/backup-<id>/.

settings.txt extras
  CHECK_ONLY=yes            only check compatibility and save the backup; do
                            not replace the firmware.
  FORCE_UNKNOWN_FIRMWARE=yes install even if this camera's vendor files are
                            not the ones this build was tested against.

---------------------------------------------------------------------------
REVERT  (back to stock)
---------------------------------------------------------------------------
  Your camera's own stock KERNEL, ROOTFS and APP were saved to
  /wifitest/backup-<id>/ before flashing. Restore only what changed:
    - AV130 board: only ROOTFS (mtd5) was written -- put the stock ROOTFS back
      (kernel + APP are already stock). Easiest is the SD autoupdate with a
      stock-ROOTFS update.gc3fw; or the U-Boot SD method with root.sqsh4 only.
    - EV330 board: KERNEL + ROOTFS were written -- restore both via U-Boot SD.
  APP (mtd7) was never changed on either board. Only ever use THIS camera's own
  backup. Full steps: docs/03-flashing-and-recovery.md.

FILES ON THIS CARD
  wifi_test.sh   entry point the stock hook calls
  install.sh     the installer (readable shell script)
  busybox        static BusyBox the installer runs under (GPL)
  uImage         Linux kernel (GPL)
  root.sqsh4     GC3-FullFW root filesystem (ipcd + BusyBox + Dropbear; no vendor)
  mtdflash       flash writer with read-back verify (our tool)
  settings.txt   your Wi-Fi / login / NTP
===========================================================================
