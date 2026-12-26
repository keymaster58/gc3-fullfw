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
#
# Signals (checked under $GC3_DETECT_ROOT, "" in production):
#   AV130 (AK3918AV130, GalaxyCore GC20c3/GC2053): sensor_gc20*.ko or isp_gc20*.conf
#   EV330 (AK3918EV330, SmartSens SC2331):         sensor_sc2331*.ko or isp_sc2331*.conf
# The ISP tuning file name is the reliable signal — it is the one ipcd loads
# (cap_pipeline.c DEFAULT_SENSOR_CONFIG = isp_sc2331_...). Modules are a second
# signal. If both or neither match, we return unknown so a "full" update is
# refused (the safe direction). $GC3_FAKE_BOARD still forces a value for tests
# that only exercise the decision logic; prefer GC3_DETECT_ROOT for realism.
gc3_detect_board() {
    if [ -n "${GC3_FAKE_BOARD:-}" ]; then printf '%s\n' "$GC3_FAKE_BOARD"; return 0; fi
    _r=${GC3_DETECT_ROOT:-}
    _av=0; _ev=0
    { ls "$_r"/usr/modules/sensor_gc20*.ko >/dev/null 2>&1 \
      || ls "$_r"/etc/config/isp_gc20*.conf >/dev/null 2>&1 \
      || ls "$_r"/etc/isp_gc20*.conf >/dev/null 2>&1; } && _av=1
    { ls "$_r"/usr/modules/sensor_sc2331*.ko >/dev/null 2>&1 \
      || ls "$_r"/etc/config/isp_sc2331*.conf >/dev/null 2>&1 \
      || ls "$_r"/etc/isp_sc2331*.conf >/dev/null 2>&1; } && _ev=1
    if [ "$_av" = 1 ] && [ "$_ev" = 0 ]; then echo av130; return 0; fi
    if [ "$_ev" = 1 ] && [ "$_av" = 0 ]; then echo ev330; return 0; fi
    echo unknown   # neither, or contradictory (both) -> unknown (refuses full)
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
# Before extracting an update tar, reject any entry that is not one of the flat,
# expected names. This blocks path traversal ("../x", "/abs"), sub-directories
# ("dir/" entries) and surprise files from ever hitting the filesystem. Symlinks
# named like an expected file are caught after extraction by gc3_manifest_check.
# BusyBox-compatible (tar tf + grep).
gc3_tar_safe() {
    gts_pkg=$1
    gts_names=$(tar tf "$gts_pkg" 2>/dev/null) || { echo "cannot list tar"; return 1; }
    [ -n "$gts_names" ] || { echo "empty or unreadable tar"; return 1; }
    gts_bad=$(printf '%s\n' "$gts_names" \
        | grep -vE '^(manifest|SHA256SUMS|root\.sqsh4|app\.sqsh4|autoupdate-full\.bin)$')
    [ -z "$gts_bad" ] || { echo "tar has disallowed entries:$(printf ' %s' $gts_bad)"; return 1; }
    echo "tar entries ok"
    return 0
}

gc3_manifest_check() {
    gmc_d=$1
    [ -f "$gmc_d/manifest" ]   && [ ! -L "$gmc_d/manifest" ]   || { echo "no/!regular manifest"; return 1; }
    [ -f "$gmc_d/SHA256SUMS" ] && [ ! -L "$gmc_d/SHA256SUMS" ] || { echo "no/!regular SHA256SUMS"; return 1; }
    if awk '!/^(format|target|version|board|image)=/ && NF {exit 1}' "$gmc_d/manifest"; then :; else
        echo "manifest has unexpected keys/content"; return 1; fi
    gmc_dup=$(awk -F= '/=/{k[$1]++} END{for(x in k) if(k[x]>1) print x}' "$gmc_d/manifest")
    [ -z "$gmc_dup" ] || { echo "duplicate key(s): $gmc_dup"; return 1; }
    # required fields must be present (format=1 covered below)
    gmc_fmt=$(sed -n 's/^format=//p' "$gmc_d/manifest" | head -1 | tr -d '\r\n ')
    [ "$gmc_fmt" = 1 ] || { echo "missing/unsupported format '$gmc_fmt'"; return 1; }
    gmc_t=$(sed -n 's/^target=//p' "$gmc_d/manifest" | head -1 | tr -d '\r\n ')
    gmc_img=$(sed -n 's/^image=//p' "$gmc_d/manifest" | head -1 | tr -d '\r\n ')
    [ -n "$gmc_t" ]   || { echo "missing target field"; return 1; }
    [ -n "$gmc_img" ] || { echo "missing image field"; return 1; }
    case "$gmc_t" in
      rootfs) gmc_exp=root.sqsh4 ;;
      app)    gmc_exp=app.sqsh4 ;;
      full)   gmc_exp=autoupdate-full.bin ;;
      *) echo "unknown target '$gmc_t'"; return 1 ;;
    esac
    [ "$gmc_img" = "$gmc_exp" ] || { echo "manifest image '$gmc_img' != expected '$gmc_exp'"; return 1; }
    gmc_re=$(printf '%s' "$gmc_exp" | sed 's/\./\\./g')
    # only the three expected entries, each a regular file (no symlinks, no dirs)
    gmc_extra=
    for gmc_f in "$gmc_d"/* "$gmc_d"/.[!.]*; do
        [ -e "$gmc_f" ] || [ -L "$gmc_f" ] || continue
        gmc_bn=${gmc_f##*/}
        case "$gmc_bn" in
          manifest|SHA256SUMS|"$gmc_exp")
            if [ -L "$gmc_f" ] || [ -d "$gmc_f" ]; then echo "'$gmc_bn' is a symlink/dir: reject"; return 1; fi ;;
          *) gmc_extra="$gmc_extra $gmc_bn" ;;
        esac
    done
    [ -z "$gmc_extra" ] || { echo "unexpected file(s):$gmc_extra"; return 1; }
    grep -qE "  $gmc_re\$" "$gmc_d/SHA256SUMS" || { echo "SHA256SUMS does not cover $gmc_exp"; return 1; }
    [ -f "$gmc_d/$gmc_exp" ] && [ ! -L "$gmc_d/$gmc_exp" ] || { echo "no/!regular $gmc_exp in package"; return 1; }
    echo "manifest ok (target=$gmc_t image=$gmc_exp board=$(sed -n 's/^board=//p' "$gmc_d/manifest" | head -1 | tr -d '\r\n '))"
    return 0
}
