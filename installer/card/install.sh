#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 keymaster (GC3-FullFW)
# ============================================================================
#  GC3-FullFW  first-install  (copyright-clean, on-camera)
# ----------------------------------------------------------------------------
#  Started by wifitest/wifi_test.sh, runs from RAM under a static BusyBox.
#
#  Order:
#    1. read settings, resolve partitions, check this is the camera we know
#    2. save a backup of KERNEL/ROOTFS/APP to the card
#    3. set up the CONFIG partition: Wi-Fi, passwords, extracted vendor files
#    4. flash KERNEL + our free ROOTFS, verify, restart
#
#  The stock APP partition is LEFT UNTOUCHED and keeps serving the vendor
#  libraries/modules at runtime (mounted ro at /usr). The only vendor files
#  that live in the stock ROOTFS (cfg80211.ko and the ISP tuning) are copied
#  into the CONFIG partition. NOTHING copyright-protected ships on the card:
#  every vendor blob is read from the camera's own flash during this install.
#
#  Until step 4 nothing on flash is changed. U-Boot is never touched.
# ============================================================================
CARD="$1"; [ -n "$CARD" ] || CARD=/mnt/wifitest
W=/tmp/akost
LOG="$CARD/install.log"
RESULT="$CARD/RESULT.txt"
PATH=$W/bin; export PATH

: > "$LOG" 2>/dev/null
log(){ echo "[$(cut -d' ' -f1 /proc/uptime 2>/dev/null)] $*" >> "$LOG"; sync; }
leds(){ echo "$1" >/sys/class/leds/red_led/brightness 2>/dev/null; echo "$2" >/sys/class/leds/blue_led/brightness 2>/dev/null; }
set_led(){ echo "$1" > $W/led 2>/dev/null; }
# This camera has a RED and a WHITE LED (node blue_led drives white). The stock
# firmware only ever blinks RED when not connected, so WHITE is our signal: any
# white activity means THIS installer is running, never the stock firmware.
led_loop(){ while :; do case "$(cat $W/led 2>/dev/null)" in
    flash) leds 1 0; sleep 0.15; leds 0 1; sleep 0.15 ;;   # red<->white fast = WRITING, do NOT power off
    done)  leds 0 1; sleep 4 ;;                             # white steady = success
    error) leds 0 1; sleep 0.15; leds 0 0; sleep 0.15 ;;    # white fast strobe = failed (see RESULT.txt)
    *)     leds 0 1; sleep 1.2; leds 0 0; sleep 0.6 ;;      # white slow = installer preparing
  esac; done; }
fail(){ log "FAIL: $*"; set_led error
  { echo "GC3-FullFW install did NOT complete. The camera was not changed, or can be"
    echo "restored from the backup on this card. Reason:"; echo
    echo "  $*"; echo; echo "A log is in wifitest/install.log."; } > "$RESULT" 2>/dev/null
  sync; exit 1; }

mkdir -p $W; echo work > $W/led; led_loop &
log "GC3-FullFW installer, kernel $(uname -r)"
{ echo "GC3-FullFW install is running or was interrupted."
  echo "If the camera is off now, it did not finish -- power on again with the card in."
} > "$RESULT" 2>/dev/null; sync

# ---------------------------------------------------------------- settings ---
[ -f "$CARD/settings.txt" ] || fail "settings.txt is missing from the card."
BOM=$(printf '\357\273\277')
sed 's/\r$//' "$CARD/settings.txt" | sed "1s/^$BOM//" > $W/settings
setting(){ sed -n "s/^$1=//p" $W/settings | head -n1; }
WIFI_SSID=$(setting WIFI_SSID);        WIFI_PASSWORD=$(setting WIFI_PASSWORD)
RTSP_USER=$(setting RTSP_USER);        RTSP_PASSWORD=$(setting RTSP_PASSWORD)
ROOT_PASSWORD=$(setting ROOT_PASSWORD); NTP_SERVER=$(setting NTP_SERVER)
CHECK_ONLY=$(setting CHECK_ONLY);      FORCE=$(setting FORCE_UNKNOWN_FIRMWARE)
[ -n "$RTSP_USER" ] || RTSP_USER=camera
url_safe(){ case "$1" in *[!A-Za-z0-9._~-]*) return 1;; esac; return 0; }
for v in "$RTSP_USER" "$RTSP_PASSWORD" "$ROOT_PASSWORD"; do
  [ -z "$v" ] || url_safe "$v" || fail "User name and passwords may use only letters, digits and - _ . ~"
done

# ------------------------------------------------------------- partitions ----
MF=/proc/mtd
pnum(){ grep "\"$1\"" $MF | sed -n 's/^mtd\([0-9]\{1,\}\):.*/\1/p' | head -1; }
psize(){ printf '%d' "0x$(grep "\"$1\"" "$MF" | awk '{print $2}' | head -1)"; }
MK=$(pnum KERNEL); MR=$(pnum ROOTFS); MC=$(pnum CONFIG); MA=$(pnum APP)
[ -n "$MK" ] && [ -n "$MR" ] && [ -n "$MC" ] || fail "could not find KERNEL/ROOTFS/CONFIG partitions in /proc/mtd"
log "KERNEL=mtd$MK ROOTFS=mtd$MR CONFIG=mtd$MC APP=mtd$MA"

# ------------------------------------------------------------- board detect --
# The GNCC GC3 ships with more than one internal board (tell them apart by FCC
# ID: 2A24P-GC1 / 2A3PR-GC3 -- both the same product). We detect the board here:
# EV330 (Anyka AK3918EV330, SmartSens SC2331): the installer ships a matching
#   custom KERNEL and flashes KERNEL + ROOTFS.
# AV130 (Anyka AK3918AV130, GalaxyCore gc20c3): its stock kernel 4.4.x already
#   boots a squashfs rootfs with init=/sbin/init, so we keep the stock KERNEL
#   and APP untouched and flash the ROOTFS only. The shipped uImage is the EV330
#   kernel and must NEVER be written to an AV130 (cross-flash guard below).
BOARD=ev330
if [ -e /usr/modules/sensor_gc20c3.ko ] || ls /etc/isp_gc20c3*.conf >/dev/null 2>&1; then
  BOARD=av130
fi
log "board detected: $BOARD"

# ---------------------------------------------- sanity: stock + vendor libs --
if [ ! -e /usr/lib/libplat_vi.so ]; then
  [ "$FORCE" = yes ] || fail "vendor libraries not at /usr/lib -- is the camera on STOCK firmware? Restore stock first, or set FORCE_UNKNOWN_FIRMWARE=yes."
  log "WARN: vendor libs missing, continuing (FORCE)"
fi
CFG80211=$(find /lib/modules -name cfg80211.ko 2>/dev/null | head -1)
ISP=$(ls /etc/isp_*.conf 2>/dev/null | head -1)
if [ -z "$CFG80211" ]; then [ "$FORCE" = yes ] || fail "cfg80211.ko not found in stock /lib/modules"; fi
if [ -z "$ISP" ];      then [ "$FORCE" = yes ] || fail "ISP tuning isp_*.conf not found in stock /etc"; fi
log "vendor files to extract: ${CFG80211:-none} ; ${ISP:-none}"

# -------------------------------------------------- card files + size check --
# ROOTFS + mtdflash are always needed; uImage only on an EV330 board.
for f in root.sqsh4 mtdflash; do [ -s "$CARD/$f" ] || fail "missing card file: $f"; done
cp "$CARD/mtdflash" $W/mtdflash; chmod +x $W/mtdflash
rs=$(stat -c%s "$CARD/root.sqsh4")
[ "$rs" -le "$(psize ROOTFS)" ] || fail "root.sqsh4 ($rs) larger than ROOTFS partition"
if [ "$BOARD" = ev330 ]; then
  [ -s "$CARD/uImage" ] || fail "missing card file: uImage (required on an EV330 board)"
  ks=$(stat -c%s "$CARD/uImage")
  [ "$ks" -le "$(psize KERNEL)" ] || fail "uImage ($ks) larger than KERNEL partition"
  log "card files ok: uImage=$ks root.sqsh4=$rs"
else
  log "card files ok: root.sqsh4=$rs (AV130: stock kernel kept, uImage not used)"
fi

# --------------------------------------------------------- camera id + rng ---
camera_id(){
  id=$(sed 's/[^A-Za-z0-9_-]//g' /etc/config/backup-id 2>/dev/null | cut -c1-32)
  [ -n "$id" ] || id=$(sed 's/[^A-Fa-f0-9]//g' /etc/config/wifimac.txt 2>/dev/null | cut -c1-12)
  [ -n "$id" ] || id=unknown-$(head -c4 /dev/urandom | hexdump -v -e '4/1 "%02x"' 2>/dev/null)
  echo "$id"; }
ID=$(camera_id); log "camera id: $ID"
# this SoC has no hardware RNG and the kernel has seen little this early: seed it
{ cat /dev/mtdblock$MC /dev/mtdblock1 2>/dev/null
  cat /proc/interrupts /proc/stat /proc/uptime /proc/meminfo 2>/dev/null; date; } > /dev/urandom 2>/dev/null
randpw(){ { head -c 256 /dev/urandom; date; cat /proc/uptime; } | md5sum | cut -c1-20; }

# ----------------------------------------------------------------- backup ----
BK="$CARD/backup-$ID"
if [ -f "$BK/BACKUP-OK" ]; then log "backup already on the card, keeping it"
else
  rm -rf "$BK"; mkdir -p "$BK" || fail "could not write backup to the card"
  log "saving backup (KERNEL, ROOTFS, APP) to $BK ..."
  dd if=/dev/mtd$MK of="$BK/kernel.bin" 2>/dev/null || fail "backup KERNEL failed"
  dd if=/dev/mtd$MR of="$BK/rootfs.bin" 2>/dev/null || fail "backup ROOTFS failed"
  dd if=/dev/mtd$MA of="$BK/app.bin"    2>/dev/null
  sync; echo "$ID" > "$BK/BACKUP-OK"; sync
  log "backup done"
fi

# --------------------------------------------------------------- passwords ---
[ -n "$RTSP_PASSWORD" ] || RTSP_PASSWORD=$(randpw)
[ -n "$ROOT_PASSWORD" ] || ROOT_PASSWORD=$(randpw)
[ ${#RTSP_PASSWORD} -ge 8 ] && [ ${#ROOT_PASSWORD} -ge 8 ] || fail "could not create the passwords (need at least 8 characters)"
ROOT_HASH=$(mkpasswd -m sha256 "$ROOT_PASSWORD")
case "$ROOT_HASH" in '$5$'*) ;; *) fail "could not create the SSH password hash";; esac

# ---------------------------------------------------------- CHECK_ONLY exit --
if [ "$CHECK_ONLY" = yes ]; then
  set_led "done"
  { echo "GC3-FullFW check finished. This camera looks compatible and a backup was saved"
    echo "to backup-$ID on the card. The firmware was NOT changed (CHECK_ONLY=yes)."
  } > "$RESULT"; sync; log "CHECK_ONLY: done, not flashing"; exit 0
fi

# ------------------------------------------------------- CONFIG partition ----
MP=/tmp/cfgpart; mkdir -p $MP; UM=0
if mount -t jffs2 /dev/mtdblock$MC $MP 2>/dev/null; then CDIR=$MP; UM=1
elif mountpoint -q /etc/config 2>/dev/null; then CDIR=/etc/config
else fail "cannot mount CONFIG partition (mtd$MC)"; fi
log "CONFIG mounted at $CDIR"
# keep the camera-identity + sensor-tuning files, clear everything else
for f in $CDIR/* $CDIR/.[!.]*; do case "${f##*/}" in
  wifimac.txt|sn.txt|isp_*.conf|'*'|'.[!.]*') ;; *) rm -rf "$f";; esac; done
mkdir -p $CDIR/dropbear
log "CONFIG free after clear: $(df $CDIR 2>/dev/null | sed -n 2p)"
# cfg80211.ko is ~273K and the CONFIG partition is only ~400K jffs2; store it
# gzip-compressed (~115K) and let the firmware gunzip it at boot (S40wifi).
if [ -n "$CFG80211" ]; then
  gzip -9 -c "$CFG80211" > $CDIR/cfg80211.ko.gz 2>>"$LOG" \
    || fail "could not store cfg80211.ko.gz into CONFIG (partition full?)"
  log "cfg80211.ko.gz stored: $(stat -c%s $CDIR/cfg80211.ko.gz 2>/dev/null) bytes"
fi
[ -n "$ISP" ] && [ ! -f "$CDIR/$(basename "$ISP")" ] && cp "$ISP" $CDIR/
log "CONFIG free after writes: $(df $CDIR 2>/dev/null | sed -n 2p)"
umask 077
printf 'ssid=%s\npsk=%s\n' "$WIFI_SSID" "$WIFI_PASSWORD" > $CDIR/wifi.conf
{ echo "http_user = $RTSP_USER"; echo "http_pass = $RTSP_PASSWORD"; } > $CDIR/ipcd.conf
echo "--main-kbps 2000" > $CDIR/ipcd.args
echo "root:$ROOT_HASH:::::::" > $CDIR/shadow
head -c 512 /dev/urandom > $CDIR/seed
[ -z "$NTP_SERVER" ] || echo "$NTP_SERVER" > $CDIR/ntp_server
echo "$ID" > $CDIR/backup-id
sync
grep -q "^ssid=" $CDIR/wifi.conf && grep -q "^http_pass" $CDIR/ipcd.conf && grep -q "^root:" $CDIR/shadow \
  || fail "the settings did not reach the CONFIG partition"
MAC=$(sed 's/[^A-Fa-f0-9:]//g' /etc/config/wifimac.txt 2>/dev/null | head -1)
[ "$UM" = 1 ] && umount $MP
log "CONFIG partition ready"

# -------------------------------------------------------- CAMERA-ACCESS ------
ACCESS="$CARD/CAMERA-ACCESS-$ID.txt"
{ echo "GC3-FullFW: access data of this camera. Keep this file private."; echo
  echo "Serial / id:   $ID"
  echo "Wi-Fi MAC:     ${MAC:-unknown}"; echo
  echo "Main stream:   rtsp://$RTSP_USER:$RTSP_PASSWORD@CAMERA-ADDRESS:8554/main"
  echo "Sub stream:    rtsp://$RTSP_USER:$RTSP_PASSWORD@CAMERA-ADDRESS:8554/sub"
  echo "Web page:      http://CAMERA-ADDRESS/   (same user and password)"
  echo "ONVIF:         http://CAMERA-ADDRESS:80/onvif/device_service  (same user/password)"
  echo "SSH:           ssh root@CAMERA-ADDRESS   password: $ROOT_PASSWORD"; echo
  echo "CAMERA-ADDRESS: the camera joins the Wi-Fi above; look for 'gc3' in your router."
} > "$ACCESS"; sync

# -------------------- flash (watchdog NOT armed in wifitest -> no 'wdt') -----
set_led flash
if [ "$BOARD" = ev330 ]; then
  log "flashing KERNEL (mtd$MK) ..."
  $W/mtdflash "$CARD/uImage"     /dev/mtd$MK >> "$LOG" 2>&1 || fail "KERNEL flash/verify failed"
  log "flashing ROOTFS (mtd$MR) ..."
  $W/mtdflash "$CARD/root.sqsh4" /dev/mtd$MR >> "$LOG" 2>&1 || fail "ROOTFS flash/verify failed"
  log "flash + read-back verify OK (kernel + rootfs)"
else
  # AV130/GC3: ROOTFS only. The stock kernel + APP stay as-is. Cross-flash
  # guard: the shipped uImage is the EV330 kernel — never write it here.
  log "AV130: keeping stock KERNEL (mtd$MK) and APP (mtd$MA); flashing ROOTFS only"
  $W/mtdflash "$CARD/root.sqsh4" /dev/mtd$MR >> "$LOG" 2>&1 || fail "ROOTFS flash/verify failed"
  log "flash + read-back verify OK (rootfs only, stock kernel kept)"
fi

# ------------------------------------------------------------------- done ----
set_led "done"
{ echo "GC3-FullFW install finished -- the camera is restarting into the new firmware."; echo
  echo "Access data:  CAMERA-ACCESS-$ID.txt on this card."
  echo "Old firmware: backup-$ID on this card (KERNEL, ROOTFS, APP)."
} > "$RESULT"; sync
log "install complete; rebooting"
sleep 2
reboot -f
