# gc3-board-guard.sh — board/SoC detection + firmware cross-flash guard.
#
# Sourced by /etc/init.d/S05autoupdate before any flash. No side effects on
# source (only defines functions). Kept as a standalone, unit-testable unit so
# the decision logic can be verified on a host without a camera.
#
# Detection reuses the same signal the SD-card installer uses
# (installer/card/install.sh): the GC3 ships on two internal boards, told apart
# by their sensor. AV130 (AK3918AV130, GalaxyCore gc20c3) keeps its stock
# kernel; EV330 (AK3918EV330, SmartSens SC2331) runs our custom kernel. A "full"
# update contains a KERNEL (mtd4) and is therefore board-specific: the EV330
# kernel must NEVER be written to an AV130. ROOTFS/APP images are board-neutral
# (one rootfs serves both boards, the right ipcd is chosen at boot) -> board=any.

# Print the running camera's board: ev330 | av130 | unknown.
# $GC3_FAKE_BOARD overrides detection (used by the host test only).
gc3_detect_board() {
    if [ -n "${GC3_FAKE_BOARD:-}" ]; then printf '%s\n' "$GC3_FAKE_BOARD"; return 0; fi
    if [ -e /usr/modules/sensor_gc20c3.ko ] \
       || ls /etc/config/isp_gc20*.conf >/dev/null 2>&1 \
       || ls /etc/isp_gc20*.conf >/dev/null 2>&1; then
        echo av130; return 0
    fi
    if [ -e /usr/modules/sensor_sc2331.ko ] \
       || ls /etc/config/isp_sc2331*.conf >/dev/null 2>&1 \
       || ls /etc/isp_sc2331*.conf >/dev/null 2>&1; then
        echo ev330; return 0
    fi
    echo unknown
}

# Decide whether an update image may be flashed on this camera.
#   $1 = target  : rootfs | app | full
#   $2 = board   : manifest 'board' field (may be empty for a bare image)
# Prints a one-line human-readable reason. Returns 0 to ACCEPT, 1 to REJECT.
gc3_board_allow() {
    gba_t=$1; gba_b=$2; gba_d=$(gc3_detect_board)
    case "$gba_t" in
      rootfs|app)
        # board-neutral images: accept 'any' or an empty tag; a tag that names
        # a specific board must match the hardware.
        case "$gba_b" in
          ""|any)      echo "$gba_t board=${gba_b:-none} (hw=$gba_d): accept (board-neutral)"; return 0 ;;
          ev330|av130)
            if [ "$gba_b" = "$gba_d" ]; then echo "$gba_t board=$gba_b matches hw=$gba_d: accept"; return 0
            else echo "$gba_t board=$gba_b does not match hw=$gba_d: reject"; return 1; fi ;;
          *)           echo "$gba_t invalid board '$gba_b': reject"; return 1 ;;
        esac ;;
      full)
        # board-specific (contains a KERNEL): require a valid tag that matches
        # positively-identified hardware. Missing tag, 'any', unknown hw, or a
        # mismatch are all rejected.
        case "$gba_b" in
          ev330|av130) ;;
          "")          echo "full update without board tag: reject"; return 1 ;;
          any)         echo "full update board=any (must be board-specific): reject"; return 1 ;;
          *)           echo "full update invalid board '$gba_b': reject"; return 1 ;;
        esac
        if [ "$gba_d" = unknown ]; then echo "full board=$gba_b but hw board could not be identified: reject"; return 1; fi
        if [ "$gba_b" = "$gba_d" ]; then echo "full board=$gba_b matches hw=$gba_d: accept"; return 0
        else echo "full board=$gba_b on hw=$gba_d: reject (cross-flash guard)"; return 1; fi ;;
      *) echo "unknown target '$gba_t': reject"; return 1 ;;
    esac
}

# Validate an unpacked update package for structure/consistency (NOT integrity;
# the caller runs sha256sum -c separately). Guards against ambiguous manifests:
# unexpected or duplicate keys, a wrong format, a manifest image name that does
# not match the target, stray files in the package, or a SHA256SUMS that does
# not cover the image actually flashed.
#   $1 = directory holding manifest, SHA256SUMS and the image
# Prints a one-line reason. Returns 0 if valid, 1 otherwise.
gc3_manifest_check() {
    gmc_d=$1
    [ -f "$gmc_d/manifest" ]   || { echo "no manifest"; return 1; }
    [ -f "$gmc_d/SHA256SUMS" ] || { echo "no SHA256SUMS"; return 1; }
    if awk '!/^(format|target|version|board|image)=/ && NF {exit 1}' "$gmc_d/manifest"; then :; else
        echo "manifest has unexpected keys/content"; return 1; fi
    gmc_dup=$(awk -F= '/=/{k[$1]++} END{for(x in k) if(k[x]>1) print x}' "$gmc_d/manifest")
    [ -z "$gmc_dup" ] || { echo "duplicate key(s): $gmc_dup"; return 1; }
    gmc_fmt=$(sed -n 's/^format=//p' "$gmc_d/manifest" | head -1 | tr -d '\r\n ')
    [ "$gmc_fmt" = 1 ] || { echo "unsupported manifest format '$gmc_fmt'"; return 1; }
    gmc_t=$(sed -n 's/^target=//p' "$gmc_d/manifest" | head -1 | tr -d '\r\n ')
    gmc_img=$(sed -n 's/^image=//p' "$gmc_d/manifest" | head -1 | tr -d '\r\n ')
    case "$gmc_t" in
      rootfs) gmc_exp=root.sqsh4 ;;
      app)    gmc_exp=app.sqsh4 ;;
      full)   gmc_exp=autoupdate-full.bin ;;
      *) echo "unknown target '$gmc_t'"; return 1 ;;
    esac
    [ "$gmc_img" = "$gmc_exp" ] || { echo "manifest image '$gmc_img' != expected '$gmc_exp'"; return 1; }
    gmc_re=$(printf '%s' "$gmc_exp" | sed 's/\./\\./g')
    gmc_extra=
    for gmc_f in "$gmc_d"/*; do
        [ -e "$gmc_f" ] || continue
        gmc_bn=${gmc_f##*/}
        case "$gmc_bn" in
          manifest|SHA256SUMS|"$gmc_exp") ;;
          *) gmc_extra="$gmc_extra $gmc_bn" ;;
        esac
    done
    [ -z "$gmc_extra" ] || { echo "unexpected file(s):$gmc_extra"; return 1; }
    grep -qE "  $gmc_re\$" "$gmc_d/SHA256SUMS" || { echo "SHA256SUMS does not cover $gmc_exp"; return 1; }
    [ -f "$gmc_d/$gmc_exp" ] || { echo "no $gmc_exp in package"; return 1; }
    echo "manifest ok (target=$gmc_t image=$gmc_exp board=$(sed -n 's/^board=//p' "$gmc_d/manifest" | head -1 | tr -d '\r\n '))"
    return 0
}
