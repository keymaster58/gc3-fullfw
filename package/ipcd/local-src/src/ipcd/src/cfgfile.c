/*
 * cfgfile.c — persistent capture config (/etc/config/ipcd.conf).
 *
 * Format: simple key = value INI, one pair per line. Comments
 * start with '#'. Whitespace around '=' and at line ends is
 * trimmed. Unknown keys are ignored (forward-compat).
 *
 * Example:
 *
 *   # ipcd capture config
 *   fps          = 15
 *   main_kbps    = 2000
 *   sub_kbps     = 300
 *   main_codec   = h264
 *   sub_codec    = h264
 *   enable_main  = 1
 *   enable_sub   = 1
 *   rtsp_port    = 8554
 *   ir_d2n_lum   = 8600
 *   ir_n2d_lum   = 1024
 *   sensor_cfg   = /etc/config/isp_sc2331_mipi_2lane_h3b_15fps.conf
 *
 * Atomic save: write to ipcd.conf.tmp then rename. A power-off
 * mid-write leaves either the previous good file or the new one,
 * never a partial.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <strings.h>
#include <pthread.h>
#include <sys/stat.h>

#include "ipcd.h"
#include "recorder.h"
#include "nas.h"
#include "recorder.h"

/* ---------------------------------------------------------------- */
/* Helpers                                                          */
/* ---------------------------------------------------------------- */
static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' ||
                     e[-1] == '\r' || e[-1] == '\n')) {
        *--e = 0;
    }
    return s;
}

static int parse_codec(const char *v, cap_codec_t *out)
{
    if (!strcasecmp(v, "h264") || !strcasecmp(v, "avc"))  {
        *out = CAP_CODEC_H264; return 0;
    }
    if (!strcasecmp(v, "h265") || !strcasecmp(v, "hevc")) {
        *out = CAP_CODEC_HEVC; return 0;
    }
    return -1;
}

static const char *codec_name(cap_codec_t c)
{
    return c == CAP_CODEC_HEVC ? "h265" : "h264";
}

/* sensor_cfg is a string we may need to strdup so the cfg owns it
 * across edits. We keep a single static buffer per cfg (i.e. once
 * loaded, the same buffer is reused on subsequent loads). */
static char g_sensor_path_buf[256];

/* ---------------------------------------------------------------- */
/* Auth credentials live alongside the capture cfg in the same      */
/* INI file — they're not part of struct capture_cfg because they   */
/* don't influence the pipeline, but the same load/save plumbing    */
/* is the path of least resistance.                                 */
/*                                                                  */
/* These are accessed by auth.c via the cfgfile_get_creds /         */
/* cfgfile_set_creds helpers; from auth.c's point of view they're   */
/* opaque storage. The actual values are kept in module-static      */
/* state below, populated by ipcd_cfg_load and persisted by         */
/* ipcd_cfg_save (which we update to also write the http_user/      */
/* http_pass keys).                                                 */
/* ---------------------------------------------------------------- */
#define AUTH_USER_BUF_MAX 33    /* match auth.c's AUTH_USER_MAX + NUL */
#define AUTH_PASS_BUF_MAX 65
static char g_http_user[AUTH_USER_BUF_MAX];
static char g_http_pass[AUTH_PASS_BUF_MAX];

int cfgfile_get_creds(char *user, size_t ulen, char *pass, size_t plen)
{
    if (user && ulen) snprintf(user, ulen, "%s", g_http_user);
    if (pass && plen) snprintf(pass, plen, "%s", g_http_pass);
    return 0;
}

int cfgfile_set_creds(const char *user, const char *pass)
{
    snprintf(g_http_user, sizeof(g_http_user), "%s", user ? user : "");
    snprintf(g_http_pass, sizeof(g_http_pass), "%s", pass ? pass : "");
    /* Persist by re-saving the whole config. We need a current
     * capture_cfg to do this — fetch via the global. */
    struct capture_cfg cur;
    capture_cfg_get(&cur);
    return ipcd_cfg_save(&cur);
}

/* ---------------------------------------------------------------- */
/* Load                                                             */
/* ---------------------------------------------------------------- */
int ipcd_cfg_load(struct capture_cfg *cfg)
{
    if (!cfg) return -1;

    FILE *f = fopen(IPCD_CONF_PATH, "r");
    if (!f) return -1;

    char line[512];
    int  applied = 0;

    while (fgets(line, sizeof(line), f)) {
        /* Strip comments */
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;

        char *p = trim(line);
        if (!*p) continue;

        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = trim(p);
        char *v = trim(eq + 1);
        if (!*k || !*v) continue;

        if      (!strcmp(k, "fps"))          cfg->fps          = atoi(v);
        else if (!strcmp(k, "gop_sec"))      cfg->gop_sec      = atoi(v);
        else if (!strcmp(k, "main_kbps"))    cfg->main_kbps    = atoi(v);
        else if (!strcmp(k, "sub_kbps"))     cfg->sub_kbps     = atoi(v);
        else if (!strcmp(k, "rtsp_port"))    cfg->rtsp_port    = atoi(v);
        else if (!strcmp(k, "enable_main"))  cfg->enable_main  = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "enable_sub"))   cfg->enable_sub   = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "feed_watchdog"))cfg->feed_watchdog= atoi(v) ? 1 : 0;
        else if (!strcmp(k, "ir_enable"))    cfg->ir_enable    = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "main_codec")) {
            cap_codec_t c; if (parse_codec(v, &c) == 0) cfg->main_codec = c;
        }
        else if (!strcmp(k, "sub_codec")) {
            cap_codec_t c; if (parse_codec(v, &c) == 0) cfg->sub_codec  = c;
        }
        else if (!strcmp(k, "sensor_cfg")) {
            snprintf(g_sensor_path_buf, sizeof(g_sensor_path_buf),
                     "%s", v);
            cfg->sensor_cfg_path = g_sensor_path_buf;
        }
        /* Note: ir_d2n_lum / ir_n2d_lum aren't part of capture_cfg.
         * They live in ir.c's static state. We expose them as a
         * separate API call; see ir_set_thresholds(). For now we
         * just parse and forward. */
        else if (!strcmp(k, "no_sharpen")) {
            cfg->no_sharpen = atoi(v);
        }
        else if (!strcmp(k, "max_exp_lines")) {
            /* Caps exposure so the sensor holds its target fps. 0 keeps
             * the ISP config file's own table, which is what boards with
             * a sane night entry want (GT1 Pro: 10 fps / 2700 lines). */
            cfg->max_exp_lines = (unsigned)strtoul(v, NULL, 10);
        }
        else if (!strcmp(k, "ir_d2n_lum") || !strcmp(k, "ir_n2d_lum")) {
            unsigned int u = (unsigned)strtoul(v, NULL, 10);
            ir_set_threshold(k[3] == 'd' /* 'd2n' */, u);
        }
        else if (!strcmp(k, "ir_peek_s")) {
            ir_set_peek_interval((unsigned)strtoul(v, NULL, 10));
        }
        else if (!strcmp(k, "ir_softps")) {
            ir_set_softps(atoi(v));
        }
        else if (!strcmp(k, "ir_softps_confirm")) {
            ir_set_softps_confirm(atoi(v));
        }
        else if (!strcmp(k, "ir_softps_hold_s")) {
            ir_set_softps_hold(atoi(v));
        }
        else if (!strcmp(k, "img_brightness")) {
            isp_ctl_set_brightness(atoi(v));
        }
        else if (!strcmp(k, "img_contrast")) {
            isp_ctl_set_contrast(atoi(v));
        }
        else if (!strcmp(k, "img_flip")) {
            isp_ctl_set_flip(atoi(v));
        }
        else if (!strcmp(k, "mask")) {
            mask_set_config(v);
        }
        else if (!strcmp(k, "rtsp_udp")) {
            g_rtsp_udp = atoi(v) != 0;
        }
        else if (!strcmp(k, "md_threshold")) {
            /* Same pattern as ir_*_lum: not part of capture_cfg,
             * forwarded directly to the motion detector module. */
            motion_set_threshold(atoi(v));
        }
        else if (!strcmp(k, "md_cell_thr"))   motion_set_cell_thr(atoi(v));
        else if (!strcmp(k, "mo_name"))       motion_cfg_name(v);
        else if (!strcmp(k, "mo_webhook"))    motion_cfg_webhook(v);
        else if (!strcmp(k, "mo_mqtt_en"))    motion_cfg_mqtt_en(atoi(v));
        else if (!strcmp(k, "mo_mqtt_host"))  motion_cfg_mqtt_host(v);
        else if (!strcmp(k, "mo_mqtt_port"))  motion_cfg_mqtt_port(atoi(v));
        else if (!strcmp(k, "mo_mqtt_user"))  motion_cfg_mqtt_user(v);
        else if (!strcmp(k, "mo_mqtt_pass"))  motion_cfg_mqtt_pass(v);
        else if (!strcmp(k, "mo_mqtt_topic")) motion_cfg_mqtt_topic(v);
        else if (!strcmp(k, "mo_snap"))       motion_cfg_snap(atoi(v));
        else if (!strcmp(k, "md_zones"))      motion_zones_set(v);
        else if (!strcmp(k, "mo_sound_en"))   motion_cfg_sound_en(atoi(v));
        else if (!strcmp(k, "mo_sound_lang")) motion_cfg_sound_lang(v);
        else if (!strcmp(k, "mo_tg_en"))      motion_cfg_tg_en(atoi(v));
        else if (!strcmp(k, "mo_tg_token"))   motion_cfg_tg_token(v);
        else if (!strcmp(k, "mo_tg_chat"))    motion_cfg_tg_chat(v);
        else if (!strcmp(k, "mo_tg_caption")) motion_cfg_tg_caption(v);
        else if (!strcmp(k, "rec_enable"))    recorder_set_enable(atoi(v));
        else if (!strcmp(k, "rec_pre"))       recorder_set_pre(atoi(v));
        else if (!strcmp(k, "rec_post"))      recorder_set_post(atoi(v));
        else if (!strcmp(k, "rec_audio"))     recorder_set_audio(atoi(v));
        else if (!strcmp(k, "rec_cont"))      recorder_set_cont(atoi(v));
        else if (!strcmp(k, "rec_cont_seg"))  recorder_set_cont_seg(atoi(v));
        else if (!strcmp(k, "nas_enable"))    nas_set_enable(atoi(v));
        else if (!strcmp(k, "nas_host"))      nas_set_host(v);
        else if (!strcmp(k, "nas_port"))      nas_set_port(atoi(v));
        else if (!strcmp(k, "nas_user"))      nas_set_user(v);
        else if (!strcmp(k, "nas_pass"))      nas_set_pass(v);
        else if (!strcmp(k, "nas_dir"))       nas_set_dir(v);
        else if (!strcmp(k, "nas_motion"))    nas_set_motion(atoi(v));
        else if (!strcmp(k, "nas_cont"))      nas_set_cont(atoi(v));
        else if (!strcmp(k, "md_armed"))      motion_set_armed(atoi(v));
        else if (!strcmp(k, "mo_sched_en"))   motion_sched_set_enable(atoi(v));
        else if (!strcmp(k, "mo_sched_start"))motion_sched_set_start(atoi(v));
        else if (!strcmp(k, "mo_sched_end"))  motion_sched_set_end(atoi(v));
        else if (!strcmp(k, "mo_sched_days")) motion_sched_set_days(atoi(v));
        else if (!strcmp(k, "osd_enable"))    osd_cfg_enable(atoi(v));
        else if (!strcmp(k, "osd_x"))         osd_cfg_x(atoi(v));
        else if (!strcmp(k, "osd_y"))         osd_cfg_y(atoi(v));
        else if (!strcmp(k, "osd_size"))      osd_cfg_size(atoi(v));
        else if (!strcmp(k, "osd_fg"))        osd_cfg_fg(atoi(v));
        else if (!strcmp(k, "osd_bg"))        osd_cfg_bg(atoi(v));
        else if (!strcmp(k, "osd_format"))    osd_cfg_format(v);
        else if (!strcmp(k, "osd_font"))      osd_cfg_font(v);
        else if (!strcmp(k, "osd_time_enable")) osd_cfg_time_enable(atoi(v));
        else if (!strcmp(k, "osd_name_enable")) osd_cfg_name_enable(atoi(v));
        else if (!strcmp(k, "osd_name"))      osd_cfg_name(v);
        else if (!strcmp(k, "osd_name_top"))  osd_cfg_name_top(atoi(v));
        else if (!strcmp(k, "osd_outline"))   osd_cfg_outline(atoi(v));
        else if (!strcmp(k, "osd_tz"))        osd_cfg_tz(v);
        else if (!strcmp(k, "audio_volume_db")) {
            /* Speaker volume in dB. Same pattern: lives in
             * audio_out.c's static state, not in capture_cfg.
             * Setter clamps to a safe range. Note: if ipcd is
             * loading config before audio_out_init, the value is
             * just remembered and applied at AO open time. */
            audio_out_set_volume_db(atoi(v));
        }
        else if (!strcmp(k, "audio_in_enable")) {
            audio_in_set_enable(atoi(v));
        }
        else if (!strcmp(k, "audio_aec_enable")) {
            audio_in_set_aec_enable(atoi(v));
        }
        else if (!strcmp(k, "http_user")) {
            snprintf(g_http_user, sizeof(g_http_user), "%s", v);
        }
        else if (!strcmp(k, "http_pass")) {
            /* Stored as plaintext. The whole config dir is mode 0600
             * on the camera, so this is no worse than what every
             * other firmware does. We still don't echo it through
             * /api/config or any other endpoint. */
            snprintf(g_http_pass, sizeof(g_http_pass), "%s", v);
        }
        else continue;   /* unknown key -> ignore */

        applied++;
    }

    fclose(f);
    fprintf(stderr, "[cfg] loaded %d keys from %s\n",
            applied, IPCD_CONF_PATH);
    return 0;
}

/* ---------------------------------------------------------------- */
/* Save                                                             */
/* ---------------------------------------------------------------- */
/* One lock for every writer of IPCD_CONF_PATH (full rewrite in
 * cfg_save_locked, surgical cfg_set_key, and credential saves). They all
 * stage the same ipcd.conf.tmp and rename it, so they must be mutually
 * exclusive — two writers racing the same .tmp would corrupt it. */
static pthread_mutex_t g_cfg_write_lock = PTHREAD_MUTEX_INITIALIZER;

static int cfg_save_locked(const struct capture_cfg *cfg)
{
    char tmp[sizeof(IPCD_CONF_PATH) + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", IPCD_CONF_PATH);

    FILE *f = fopen(tmp, "w");
    if (!f) {
        fprintf(stderr, "[cfg] cannot open %s for write: %s\n",
                tmp, strerror(errno));
        return -1;
    }

    /* Resolve current IR thresholds at save time. */
    unsigned int d2n = ir_get_threshold(1);
    unsigned int n2d = ir_get_threshold(0);
    int md_thr = motion_get_threshold();
    int vol_db = audio_out_get_volume_db();
    int audio_in_en = audio_in_get_enable();
    int audio_aec_en = audio_in_get_aec_enable();

    fprintf(f,
        "# ipcd capture config — auto-generated, edits preserved\n"
        "fps           = %d\n"
        "gop_sec       = %d\n"
        "main_kbps     = %d\n"
        "sub_kbps      = %d\n"
        "rtsp_port     = %d\n"
        "enable_main   = %d\n"
        "enable_sub    = %d\n"
        "feed_watchdog = %d\n"
        "ir_enable     = %d\n"
        "max_exp_lines = %u\n"
        "no_sharpen    = %d\n"
        "main_codec    = %s\n"
        "sub_codec     = %s\n"
        "ir_d2n_lum    = %u\n"
        "ir_n2d_lum    = %u\n"
        "md_threshold  = %d\n"
        "md_cell_thr   = %d\n"
        "audio_volume_db = %d\n"
        "audio_in_enable = %d\n"
        "audio_aec_enable = %d\n",
        cfg->fps, cfg->gop_sec,
        cfg->main_kbps, cfg->sub_kbps,
        cfg->rtsp_port,
        cfg->enable_main, cfg->enable_sub,
        cfg->feed_watchdog, cfg->ir_enable,
        cfg->max_exp_lines, cfg->no_sharpen,
        codec_name(cfg->main_codec), codec_name(cfg->sub_codec),
        d2n, n2d, md_thr, motion_get_cell_thr(), vol_db, audio_in_en, audio_aec_en);

    /* motion notifications (motion_notify.c) */
    fprintf(f,
        "mo_name       = %s\n"
        "mo_webhook    = %s\n"
        "mo_mqtt_en    = %d\n"
        "mo_mqtt_host  = %s\n"
        "mo_mqtt_port  = %d\n"
        "mo_mqtt_user  = %s\n"
        "mo_mqtt_pass  = %s\n"
        "mo_mqtt_topic = %s\n"
        "mo_snap       = %d\n"
        "md_zones      = %s\n"
        "mo_sound_en   = %d\n"
        "mo_sound_lang = %s\n"
        "mo_tg_en      = %d\n"
        "mo_tg_token   = %s\n"
        "mo_tg_chat    = %s\n"
        "mo_tg_caption = %s\n"
        "rec_enable    = %d\n"
        "rec_pre       = %d\n"
        "rec_post      = %d\n"
        "rec_audio     = %d\n"
        "rec_cont      = %d\n"
        "rec_cont_seg  = %d\n"
        "md_armed      = %d\n"
        "mo_sched_en   = %d\n"
        "mo_sched_start= %d\n"
        "mo_sched_end  = %d\n"
        "mo_sched_days = %d\n",
        motion_cfg_get_name(), motion_cfg_get_webhook(),
        motion_cfg_get_mqtt_en(), motion_cfg_get_mqtt_host(),
        motion_cfg_get_mqtt_port(), motion_cfg_get_mqtt_user(),
        motion_cfg_get_mqtt_pass(), motion_cfg_get_mqtt_topic(),
        motion_cfg_get_snap(), motion_zones_get(),
        motion_cfg_get_sound_en(), motion_cfg_get_sound_lang(),
        motion_cfg_get_tg_en(),
        motion_cfg_get_tg_token(), motion_cfg_get_tg_chat(),
        motion_cfg_get_tg_caption(),
        recorder_get_enable(), recorder_get_pre(), recorder_get_post(),
        recorder_get_audio(),
        recorder_get_cont(), recorder_get_cont_seg(),
        motion_get_armed(),
        motion_sched_get_enable(), motion_sched_get_start(),
        motion_sched_get_end(), motion_sched_get_days());

    /* NAS / FTP upload (nas.c) — persist from one atomic snapshot */
    nas_info_t ni; nas_get_info(&ni);
    fprintf(f,
        "nas_enable    = %d\n"
        "nas_host      = %s\n"
        "nas_port      = %d\n"
        "nas_user      = %s\n"
        "nas_pass      = %s\n"
        "nas_dir       = %s\n"
        "nas_motion    = %d\n"
        "nas_cont      = %d\n",
        ni.enable, ni.host, ni.port,
        ni.user, ni.pass, ni.dir,
        ni.motion, ni.cont);

    /* OSD timestamp (osd.c) */
    fprintf(f,
        "osd_enable    = %d\n"
        "osd_x         = %d\n"
        "osd_y         = %d\n"
        "osd_size      = %d\n"
        "osd_fg        = %d\n"
        "osd_bg        = %d\n"
        "osd_format    = %s\n"
        "osd_font      = %s\n"
        "osd_time_enable = %d\n"
        "osd_name_enable = %d\n"
        "osd_name      = %s\n"
        "osd_name_top  = %d\n"
        "osd_outline   = %d\n"
        "osd_tz        = %s\n",
        osd_cfg_get_enable(), osd_cfg_get_x(), osd_cfg_get_y(),
        osd_cfg_get_size(), osd_cfg_get_fg(), osd_cfg_get_bg(),
        osd_cfg_get_format(), osd_cfg_get_font(),
        osd_cfg_get_time_enable(), osd_cfg_get_name_enable(),
        osd_cfg_get_name(), osd_cfg_get_name_top(),
        osd_cfg_get_outline(), osd_cfg_get_tz());

    /* Image controls (isp_ctl.c), IR soft-photosensor / peek (ir.c), RTP-over-
     * UDP flag (rtsp_server.c) and the privacy mask (mask.c). These are not in
     * struct capture_cfg; before this they were parsed on load but dropped on a
     * full rewrite, so e.g. saving credentials wiped a configured privacy mask.
     * Read them back from their owning modules and persist them here. */
    {
        int br = 0, co = 0, fl = -1;
        isp_ctl_get(&br, &co, &fl);
        fprintf(f,
            "img_brightness = %d\n"
            "img_contrast  = %d\n"
            "img_flip      = %d\n"
            "ir_peek_s     = %u\n"
            "ir_softps     = %d\n"
            "ir_softps_confirm = %d\n"
            "ir_softps_hold_s  = %d\n"
            "rtsp_udp      = %d\n",
            br, co, fl,
            ir_get_peek_interval(), ir_get_softps(),
            ir_get_softps_confirm(), ir_get_softps_hold(),
            g_rtsp_udp ? 1 : 0);

        char maskbuf[256];
        if (mask_to_csv(maskbuf, sizeof(maskbuf)) > 0 && maskbuf[0]) {
            fprintf(f, "mask          = %s\n", maskbuf);
        }
    }

    if (cfg->sensor_cfg_path && cfg->sensor_cfg_path[0]) {
        fprintf(f, "sensor_cfg    = %s\n", cfg->sensor_cfg_path);
    }

    /* Auth credentials: we only emit the keys when set, so an
     * upgrade on a camera that never enabled auth doesn't introduce
     * stray empty keys (and the file format stays parseable by
     * older ipcd binaries that don't know about these keys yet). */
    if (g_http_user[0]) {
        fprintf(f, "http_user     = %s\n", g_http_user);
    }
    if (g_http_pass[0]) {
        fprintf(f, "http_pass     = %s\n", g_http_pass);
    }

    /* Durability + error handling: a full disk makes fprintf fail silently, so
     * check ferror before we trust the file. fsync the bytes, and verify every
     * step. On any failure keep the existing good config (don't rename). */
    int werr = ferror(f);
    if (fflush(f) != 0) werr = 1;
    int fd = fileno(f);
    if (fd >= 0 && fsync(fd) != 0) werr = 1;
    if (fclose(f) != 0) werr = 1;          /* fclose can flush+fail too */

    if (werr) {
        fprintf(stderr, "[cfg] write to %s failed: %s — keeping old config\n",
                tmp, strerror(errno));
        unlink(tmp);
        return -1;
    }

    if (rename(tmp, IPCD_CONF_PATH) != 0) {
        fprintf(stderr, "[cfg] rename %s -> %s failed: %s\n",
                tmp, IPCD_CONF_PATH, strerror(errno));
        unlink(tmp);
        return -1;
    }
    fprintf(stderr, "[cfg] saved to %s\n", IPCD_CONF_PATH);
    return 0;
}

int ipcd_cfg_save(const struct capture_cfg *cfg)
{
    if (!cfg) return -1;
    pthread_mutex_lock(&g_cfg_write_lock);
    int rc = cfg_save_locked(cfg);
    pthread_mutex_unlock(&g_cfg_write_lock);
    return rc;
}

/* Surgically set one key in IPCD_CONF_PATH, preserving every other line.
 * Unlike cfg_save_locked (a full canonical rewrite) this never drops keys
 * it doesn't know about — safe for settings written from a web page while
 * other keys (ir_softps, …) must survive. key/val must be plain tokens. */
int cfg_set_key(const char *key, const char *val)
{
    if (!key || !key[0] || !val) return -1;
    /* Reject values that could inject extra config lines. */
    if (strchr(val, '\n') || strchr(val, '\r')) return -1;

    pthread_mutex_lock(&g_cfg_write_lock);

    char tmp[sizeof(IPCD_CONF_PATH) + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", IPCD_CONF_PATH);
    FILE *o = fopen(tmp, "w");
    if (!o) { pthread_mutex_unlock(&g_cfg_write_lock); return -1; }

    /* Stream the existing file line by line into the tmp file, replacing the
     * first matching key. No fixed accumulation buffer (so nothing is silently
     * dropped at a size limit) and no snprintf-length memcpy (so no OOB). A
     * line longer than the 512-byte read buffer is copied in chunks intact. */
    int werr = 0, replaced = 0;
    size_t klen = strlen(key);
    FILE *f = fopen(IPCD_CONF_PATH, "r");
    if (f) {
        char ln[512];
        int at_line_start = 1;   /* this read begins a fresh logical line */
        int skipping = 0;        /* dropping the tail chunks of a replaced line */
        while (fgets(ln, sizeof(ln), f)) {
            int ends_line = (strchr(ln, '\n') != NULL);
            if (skipping) {                 /* drop continuation of old long line */
                if (ends_line) skipping = 0;
                at_line_start = ends_line;
                continue;
            }
            if (at_line_start && !replaced) {
                const char *p = ln; while (*p == ' ' || *p == '\t') p++;
                if (!strncmp(p, key, klen)) {
                    const char *q = p + klen;
                    while (*q == ' ' || *q == '\t') q++;
                    if (*q == '=') {
                        if (fprintf(o, "%s = %s\n", key, val) < 0) werr = 1;
                        replaced = 1;
                        if (!ends_line) skipping = 1;  /* old line was chunked */
                        at_line_start = ends_line;
                        continue;
                    }
                }
            }
            if (fputs(ln, o) == EOF) werr = 1;
            at_line_start = ends_line;
        }
        fclose(f);
    }
    if (!replaced) {
        if (fprintf(o, "%s = %s\n", key, val) < 0) werr = 1;
    }

    if (ferror(o)) werr = 1;
    if (fflush(o) != 0) werr = 1;
    int fd = fileno(o);
    if (fd >= 0 && fsync(fd) != 0) werr = 1;
    if (fclose(o) != 0) werr = 1;

    int rc = -1;
    if (!werr && rename(tmp, IPCD_CONF_PATH) == 0) {
        rc = 0;
    } else {
        unlink(tmp);            /* keep the existing good config on any failure */
    }
    pthread_mutex_unlock(&g_cfg_write_lock);
    return rc;
}

/* Atomically replace the whole config with a raw buffer (web UI restore).
 * Staged as ipcd.conf.tmp, fsync'd, then renamed — under the same lock as
 * every other writer, so the live file is never truncated in place and a
 * failed write keeps the previous good config. */
int cfg_restore_raw(const char *data, size_t len)
{
    if (!data) return -1;

    pthread_mutex_lock(&g_cfg_write_lock);

    char tmp[sizeof(IPCD_CONF_PATH) + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", IPCD_CONF_PATH);
    FILE *o = fopen(tmp, "w");
    if (!o) { pthread_mutex_unlock(&g_cfg_write_lock); return -1; }

    int werr = (fwrite(data, 1, len, o) != len);
    if (ferror(o)) werr = 1;
    if (fflush(o) != 0) werr = 1;
    int fd = fileno(o);
    if (fd >= 0 && fsync(fd) != 0) werr = 1;
    if (fclose(o) != 0) werr = 1;

    int rc = -1;
    if (!werr && rename(tmp, IPCD_CONF_PATH) == 0) rc = 0;
    else unlink(tmp);

    pthread_mutex_unlock(&g_cfg_write_lock);
    return rc;
}

/* ---------------------------------------------------------------- */
/* JSON for /api/config                                            */
/* ---------------------------------------------------------------- */
size_t ipcd_cfg_to_json(const struct capture_cfg *cfg, char *out, size_t cap)
{
    if (!cfg || !out || cap < 256) return 0;
    unsigned int d2n = ir_get_threshold(1);
    unsigned int n2d = ir_get_threshold(0);
    int md_thr = motion_get_threshold();
    int vol_db = audio_out_get_volume_db();
    int audio_in_en = audio_in_get_enable();
    int audio_aec_en = audio_in_get_aec_enable();

    int n = snprintf(out, cap,
        "{"
        "\"fps\":%d,"
        "\"gop_sec\":%d,"
        "\"main_kbps\":%d,"
        "\"sub_kbps\":%d,"
        "\"rtsp_port\":%d,"
        "\"enable_main\":%d,"
        "\"enable_sub\":%d,"
        "\"feed_watchdog\":%d,"
        "\"ir_enable\":%d,"
        "\"max_exp_lines\":%u,"
        "\"no_sharpen\":%d,"
        "\"main_codec\":\"%s\","
        "\"sub_codec\":\"%s\","
        "\"ir_d2n_lum\":%u,"
        "\"ir_n2d_lum\":%u,"
        "\"md_threshold\":%d,"
        "\"audio_volume_db\":%d,"
        "\"audio_in_enable\":%d,"
        "\"audio_aec_enable\":%d,"
        "\"sensor_cfg\":\"%s\""
        "}",
        cfg->fps, cfg->gop_sec,
        cfg->main_kbps, cfg->sub_kbps,
        cfg->rtsp_port,
        cfg->enable_main, cfg->enable_sub,
        cfg->feed_watchdog, cfg->ir_enable,
        cfg->max_exp_lines, cfg->no_sharpen,
        codec_name(cfg->main_codec), codec_name(cfg->sub_codec),
        d2n, n2d, md_thr, vol_db, audio_in_en, audio_aec_en,
        cfg->sensor_cfg_path ? cfg->sensor_cfg_path : "");
    if (n < 0 || (size_t)n >= cap) return 0;
    return (size_t)n;
}
