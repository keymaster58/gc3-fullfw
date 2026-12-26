/* recorder.c — see include/recorder.h. */

#include "recorder.h"
#include "ts_mux.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#define REC_SD        "/tmp/sd"
#define REC_DIR       "/tmp/sd/rec"
#define Q_MAX         90             /* AUs buffered feed -> writer */
#define RING_MAX      160            /* pre-roll ring capacity (AUs) */
#define RING_BYTES    (4u*1024*1024) /* pre-roll ring byte cap */
#define MAX_CLIP_S    300            /* hard cap on a single clip */
#define MIN_FREE_MB   50             /* rotate oldest clips below this */

typedef struct { uint8_t *buf; size_t len; int key; uint64_t ts_ns; } au_t;

/* config (guarded by g_lock) */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_enable = 0, g_pre_s = 5, g_post_s = 15, g_fps = 15;
static int g_audio = 1;          /* record an AAC audio track (toggle) */

/* ---- audio tap (from audio_in / ipcd.h) ---- */
int  audio_in_aac_acquire(void);
void audio_in_aac_release(void);
int  audio_in_get_aac(uint8_t *out, size_t *len, uint64_t *ts_ns);
int  audio_in_aac_active(void);

#define PTS_LEAD   9000ULL       /* 0.1 s @ 90 kHz lead on the first PTS */

static uint64_t rec_mono_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ULL + (uint64_t)t.tv_nsec;
}

/* Convert a CLOCK_MONOTONIC stamp to a 90 kHz PTS relative to the clip base. */
static uint64_t pts90(uint64_t ts_ns, uint64_t base_ns)
{
    if (ts_ns < base_ns) ts_ns = base_ns;
    return (ts_ns - base_ns) * 9ULL / 100000ULL + PTS_LEAD;
}

/* Build a 7-byte ADTS header for an AAC-LC frame (8 kHz mono). */
static void make_adts(uint8_t *h, size_t aac_len)
{
    size_t fl = aac_len + 7;                 /* frame length incl. header */
    h[0] = 0xFF;
    h[1] = 0xF1;                              /* MPEG-4, layer 0, no CRC */
    h[2] = (uint8_t)((1 << 6) | (11 << 2) | 0); /* profile LC, freq_idx=11(8k), ch hi */
    h[3] = (uint8_t)((1 << 6) | ((fl >> 11) & 0x03)); /* ch=1, frame_len hi */
    h[4] = (uint8_t)((fl >> 3) & 0xFF);
    h[5] = (uint8_t)(((fl & 0x07) << 5) | 0x1F);
    h[6] = 0xFC;                              /* buffer fullness 0x7FF, 1 block */
}

/* feed -> writer queue */
static au_t          g_q[Q_MAX];
static int           g_qh = 0, g_qn = 0;
static pthread_mutex_t g_q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_q_cv   = PTHREAD_COND_INITIALIZER;

/* motion state (atomic-ish, set from motion thread) */
static volatile int    g_req_start = 0;
static volatile time_t g_stop_deadline = 0;   /* 0 = not scheduled */
static volatile int    g_recording = 0;       /* a clip is currently open */

static int g_started = 0;

/* per-clip audio state (writer thread only, except g_clip_audio_on which
 * close_clip reads to release the tap on every close path) */
static uint64_t g_clip_base_ns = 0;   /* PTS origin for the open clip */
static int      g_clip_audio_on = 0;  /* AAC tap acquired for this clip */

#define MIN_OPEN_MB   8            /* refuse to start a clip below this free */

/* ---- config accessors ---- */
void recorder_set_enable(int on){ pthread_mutex_lock(&g_lock); g_enable = on?1:0; pthread_mutex_unlock(&g_lock); }
void recorder_set_pre(int s){ if(s<0)s=0; if(s>30)s=30; pthread_mutex_lock(&g_lock); g_pre_s=s; pthread_mutex_unlock(&g_lock); }
void recorder_set_post(int s){ if(s<0)s=0; if(s>120)s=120; pthread_mutex_lock(&g_lock); g_post_s=s; pthread_mutex_unlock(&g_lock); }
void recorder_set_audio(int on){ pthread_mutex_lock(&g_lock); g_audio = on?1:0; pthread_mutex_unlock(&g_lock); }
int  recorder_get_enable(void){ return g_enable; }
int  recorder_get_pre(void){ return g_pre_s; }
int  recorder_get_post(void){ return g_post_s; }
int  recorder_get_audio(void){ return g_audio; }
int  recorder_audio_active(void){ return audio_in_aac_active(); }

/* ---- feed from the capture loop (stream 0) ---- */
void recorder_feed(const uint8_t *annexb, size_t len, int is_key)
{
    if (!g_enable || !g_started || !annexb || len == 0) return;
    uint8_t *copy = malloc(len);
    if (!copy) return;
    memcpy(copy, annexb, len);

    pthread_mutex_lock(&g_q_lock);
    if (g_qn == Q_MAX) {                 /* overflow: drop oldest, never block */
        free(g_q[g_qh].buf);
        g_qh = (g_qh + 1) % Q_MAX; g_qn--;
    }
    int t = (g_qh + g_qn) % Q_MAX;
    g_q[t].buf = copy; g_q[t].len = len; g_q[t].key = is_key ? 1 : 0;
    g_q[t].ts_ns = rec_mono_ns();
    g_qn++;
    pthread_cond_signal(&g_q_cv);
    pthread_mutex_unlock(&g_q_lock);
}

void recorder_on_motion(int on)
{
    if (on) { g_req_start = 1; g_stop_deadline = 0; }        /* cancel pending stop */
    else    { g_stop_deadline = time(NULL) + recorder_get_post(); }
}

/* ---- SD helpers ---- */
/* True only if a card is actually MOUNTED at /tmp/sd and writable. A plain
 * access(W_OK) check is not enough: when the SD is pulled the mount goes away
 * and /tmp/sd falls back to a writable dir on the RAM fs, which would falsely
 * look "present" (with RAM free space). So require /tmp/sd to live on a
 * different filesystem than its parent /tmp, i.e. be a real mount point. */
/* Card block device present? The kernel adds/removes it on insert/eject. */
static int sd_dev_present(void)
{
    return access("/dev/mmcblk0p1", F_OK) == 0 || access("/dev/mmcblk0", F_OK) == 0;
}

/* Is a filesystem actually mounted at /tmp/sd (vs the RAM-fs fallback)? */
static int sd_mounted(void)
{
    struct stat a, b;
    if (stat(REC_SD, &a) != 0 || !S_ISDIR(a.st_mode)) return 0;
    if (stat("/tmp", &b) != 0) return 0;
    return a.st_dev != b.st_dev;
}

/* Read-only, no SD writes: a card is usable only if present AND mounted. */
static int sd_ready(void)
{
    return sd_dev_present() && sd_mounted();
}

/* SD hotplug monitor: the firmware only mounts the card at boot (S06sdlog), so
 * without this a card swapped at runtime wouldn't be picked up. We poll the
 * block device and mount it when it appears / lazily unmount the stale mount
 * when it's pulled. mount options match the boot mount (vfat, sync). */
static void *sd_monitor_loop(void *arg)
{
    (void)arg;
    time_t last_try = 0;
    for (;;) {
        sleep(3);
        int dev = sd_dev_present();
        int mnt = sd_mounted();
        if (dev && !mnt) {
            time_t now = time(NULL);
            if (now - last_try >= 5) {          /* throttle mount attempts */
                last_try = now;
                mkdir(REC_SD, 0755);
                const char *d = (access("/dev/mmcblk0p1", F_OK) == 0)
                                ? "/dev/mmcblk0p1" : "/dev/mmcblk0";
                char cmd[128];
                snprintf(cmd, sizeof(cmd),
                         "mount -t vfat -o sync %s %s 2>/dev/null", d, REC_SD);
                if (system(cmd) == 0)
                    fprintf(stderr, "[rec] SD card mounted (%s)\n", d);
            }
        } else if (!dev && mnt) {
            if (system("umount -l " REC_SD " 2>/dev/null") == 0)
                fprintf(stderr, "[rec] SD card removed — unmounted\n");
        }
    }
    return NULL;
}

static unsigned long free_mb(void)
{
    struct statvfs vf;
    if (statvfs(REC_SD, &vf) != 0) return 0;
    return (unsigned long)((vf.f_bavail * (unsigned long long)vf.f_frsize) / (1024*1024));
}

/* status for the web UI */
int recorder_sd_present(void)   { return sd_ready(); }
unsigned long recorder_sd_free_mb(void) { return sd_ready() ? free_mb() : 0; }
int recorder_is_recording(void) { return g_recording; }

/* Delete oldest clips until free space is above MIN_FREE_MB (names are
 * timestamped, so lexicographically smallest == oldest). */
static void rotate_if_low(void)
{
    for (int guard = 0; guard < 1000 && free_mb() < MIN_FREE_MB; guard++) {
        DIR *d = opendir(REC_DIR);
        if (!d) return;
        char oldest[64]; oldest[0] = 0;
        struct dirent *e;
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (l < 4 || strcmp(e->d_name + l - 3, ".ts") != 0) continue;
            if (!oldest[0] || strcmp(e->d_name, oldest) < 0)
                snprintf(oldest, sizeof(oldest), "%s", e->d_name);
        }
        closedir(d);
        if (!oldest[0]) return;              /* nothing to delete */
        char path[128]; snprintf(path, sizeof(path), "%s/%s", REC_DIR, oldest);
        if (unlink(path) != 0) return;
        fprintf(stderr, "[rec] rotated out %s (low space)\n", oldest);
    }
}

/* Close the open clip. A normal close keeps the file; a clip that failed to
 * write (SD full / card pulled) or came out too small to hold real video is
 * deleted so we never leave an unusable/corrupt file behind. */
static void close_clip(ts_mux **mux, char *path)
{
    if (!*mux) return;
    /* release the audio tap first so the mic chain can spin down */
    if (g_clip_audio_on) { audio_in_aac_release(); g_clip_audio_on = 0; }
    long n = ts_mux_close(*mux);
    *mux = NULL;
    struct stat st;
    if (path[0] && (n < 0 || (stat(path, &st) == 0 && st.st_size < 65536))) {
        unlink(path);
        fprintf(stderr, "[rec] discarded unusable clip (%ld bytes)\n", n);
    } else {
        fprintf(stderr, "[rec] clip closed (%ld bytes)\n", n);
    }
    path[0] = 0;
    g_recording = 0;
}

/* ---- writer thread ---- */
static void *writer_loop(void *arg)
{
    (void)arg;
    au_t ring[RING_MAX];
    int  rh = 0, rn = 0;
    size_t ring_bytes = 0;

    ts_mux *mux = NULL;
    time_t  rec_start = 0;
    int     have_key = 0;       /* a keyframe has been written to the file */
    char    cur_path[160] = ""; /* path of the open clip, for close/delete */

    for (;;) {
        /* dequeue one AU (ownership moves to us) */
        pthread_mutex_lock(&g_q_lock);
        while (g_qn == 0) pthread_cond_wait(&g_q_cv, &g_q_lock);
        au_t au = g_q[g_qh];
        g_qh = (g_qh + 1) % Q_MAX; g_qn--;
        pthread_mutex_unlock(&g_q_lock);

        int pre_s = recorder_get_pre();
        int fps   = g_fps;
        time_t now = time(NULL);

        /* push into the pre-roll ring (ring owns the buffer now) */
        if (rn == RING_MAX) { ring_bytes -= ring[rh].len; free(ring[rh].buf); rh = (rh+1)%RING_MAX; rn--; }
        { int t = (rh+rn)%RING_MAX; ring[t] = au; rn++; ring_bytes += au.len; }
        /* trim ring to the pre-roll window (by count and bytes) */
        int keep = pre_s * fps + fps;        /* +1s margin */
        if (keep > RING_MAX) keep = RING_MAX;
        while (rn > keep || ring_bytes > RING_BYTES) {
            if (rn <= 1) break;
            ring_bytes -= ring[rh].len; free(ring[rh].buf); rh = (rh+1)%RING_MAX; rn--;
        }

        /* stop (post-roll elapsed, or hard cap) */
        if (mux && ((g_stop_deadline && now >= g_stop_deadline) ||
                    (now - rec_start >= MAX_CLIP_S))) {
            close_clip(&mux, cur_path); g_stop_deadline = 0; have_key = 0;
        }

        int dumped_ring = 0;
        if (g_req_start && !mux && g_enable) {
            g_req_start = 0;
            if (!sd_ready()) {
                fprintf(stderr, "[rec] motion but no SD card\n");
            } else {
                mkdir(REC_DIR, 0755);
                rotate_if_low();
                if (free_mb() < MIN_OPEN_MB) {
                    fprintf(stderr, "[rec] SD full, nothing to rotate — clip skipped\n");
                } else {
                    struct tm lt; localtime_r(&now, &lt);
                    char ts[24];
                    strftime(ts, sizeof(ts), "%Y%m%d-%H%M%S", &lt);
                    snprintf(cur_path, sizeof(cur_path), "%s/%s.ts", REC_DIR, ts);
                    mux = ts_mux_open(cur_path, fps);
                    if (!mux) {
                        cur_path[0] = 0;
                        fprintf(stderr, "[rec] cannot open clip file\n");
                    } else {
                        rec_start = now; g_recording = 1; g_stop_deadline = 0; have_key = 0;
                        fprintf(stderr, "[rec] clip started %s.ts\n", ts);

                        /* Acquire the AAC tap for this clip (best-effort). When
                         * the encoder is available, advertise audio in the PMT
                         * BEFORE the first keyframe emits PAT/PMT. If it isn't,
                         * release right away and record video-only. */
                        g_clip_audio_on = 0;
                        if (g_audio) {
                            int a = audio_in_aac_acquire();
                            if (a == 0) { g_clip_audio_on = 1; ts_mux_set_audio(mux, 8000, 1); }
                            else if (a > 0) { audio_in_aac_release(); }  /* encoder N/A */
                        }

                        int werr = 0, start = -1;
                        for (int i = 0; i < rn; i++) {
                            int idx = (rh+i)%RING_MAX;
                            if (ring[idx].key) { start = i; break; }
                        }
                        if (start >= 0) {
                            g_clip_base_ns = ring[(rh+start)%RING_MAX].ts_ns;
                            for (int i = start; i < rn && !werr; i++) {
                                int idx = (rh+i)%RING_MAX;
                                if (ts_mux_write_video_pts(mux, ring[idx].buf, ring[idx].len,
                                        ring[idx].key, pts90(ring[idx].ts_ns, g_clip_base_ns)) != 0)
                                    werr = 1;
                            }
                            have_key = 1;
                        }
                        dumped_ring = 1;     /* current AU already written via the ring */
                        if (werr) { close_clip(&mux, cur_path); have_key = 0; }
                    }
                }
            }
        } else if (mux && !dumped_ring) {
            /* live: only start writing at a keyframe so the file is playable */
            if (have_key || au.key) {
                if (!have_key) g_clip_base_ns = au.ts_ns;   /* first AU sets PTS origin */
                if (ts_mux_write_video_pts(mux, au.buf, au.len, au.key,
                                           pts90(au.ts_ns, g_clip_base_ns)) != 0) {
                    close_clip(&mux, cur_path);   /* SD full / pulled mid-clip */
                    have_key = 0;
                } else {
                    have_key = 1;
                }
            }
        }

        /* Interleave audio: write whatever AAC frames the pump has produced
         * since last time. Gated on have_key so the clip base PTS is valid and
         * PAT/PMT are already out. Players resync A/V by PTS. */
        if (mux && have_key && g_clip_audio_on) {
            uint8_t ab[2048]; uint64_t ats;
            for (int k = 0; k < 16; k++) {
                size_t al = sizeof(ab) - 7;      /* reserve room for an ADTS header */
                if (!audio_in_get_aac(ab + 7, &al, &ats)) break;
                const uint8_t *wp; size_t wlen;
                if (al >= 2 && ab[7] == 0xFF && (ab[8] & 0xF6) == 0xF0) {
                    wp = ab + 7; wlen = al;      /* SDK already emitted ADTS */
                } else {
                    make_adts(ab, al); wp = ab; wlen = al + 7;
                }
                if (ts_mux_write_audio_pts(mux, wp, wlen, pts90(ats, g_clip_base_ns)) != 0) {
                    close_clip(&mux, cur_path); have_key = 0; break;
                }
            }
        }
        /* note: the AU buffer is owned by the ring and freed when trimmed */
    }
    return NULL;
}

void recorder_init(int fps)
{
    if (g_started) return;
    g_fps = (fps > 0 && fps <= 60) ? fps : 15;
    pthread_t tid;
    if (pthread_create(&tid, NULL, writer_loop, NULL) == 0) {
        pthread_detach(tid);
        g_started = 1;
        fprintf(stderr, "[rec] recorder ready (fps=%d)\n", g_fps);
    }
    pthread_t mon;
    if (pthread_create(&mon, NULL, sd_monitor_loop, NULL) == 0)
        pthread_detach(mon);
}
