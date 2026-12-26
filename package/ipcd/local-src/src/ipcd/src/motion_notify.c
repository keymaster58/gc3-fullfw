/*
 * motion_notify.c — actions on a motion start/stop transition:
 *   - HTTP webhook  (POST a small JSON to a user URL)
 *   - MQTT publish  (minimal MQTT 3.1.1 QoS0 publisher, no external lib)
 *   - snapshot      (write a timestamped JPEG to the SD card)
 *
 * The ONVIF motion detector (onvif_events.c) calls motion_notify(on) on each
 * transition. Each notification runs in a short-lived detached thread so the
 * detector is never blocked by the network. All three actions are independent
 * and off by default; they are configured from ipcd.conf / the web UI.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <errno.h>
#include <sys/reboot.h>

#include "ipcd.h"
#include "tls_client.h"
#include "motion_sounds.h"

/* ---------------- configuration ---------------- */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_name[40]      = "gc3";
static char g_webhook[200]  = "";              /* http://host[:port]/path, empty=off */
static int  g_mqtt_en       = 0;
static char g_mqtt_host[80] = "";
static int  g_mqtt_port     = 1883;
static char g_mqtt_user[64] = "";
static char g_mqtt_pass[64] = "";
static char g_mqtt_topic[120] = "gc3/motion";
static int  g_snap_en       = 0;
static char g_snap_dir[80]  = "/tmp/sd/motion";
static int  g_sound_en      = 0;               /* speak on motion start */
static char g_sound_lang[8] = "de";            /* announcement language */
static int  g_tg_en         = 1;               /* Telegram on/off (keeps token/chat) */
static char g_tg_token[64]  = "";              /* Telegram bot token, empty=off */
static char g_tg_chat[32]   = "";              /* Telegram chat id */
static char g_tg_caption[80]= "";              /* caption; empty=auto */

#define CPY(dst, src) do { pthread_mutex_lock(&g_lock); \
    snprintf(dst, sizeof(dst), "%s", (src) ? (src) : ""); \
    pthread_mutex_unlock(&g_lock); } while (0)

void motion_cfg_name(const char *v)      { CPY(g_name, v); }
void motion_cfg_webhook(const char *v)   { CPY(g_webhook, v); }
void motion_cfg_mqtt_en(int v)           { g_mqtt_en = v ? 1 : 0; }
void motion_cfg_mqtt_host(const char *v) { CPY(g_mqtt_host, v); }
void motion_cfg_mqtt_port(int v)         { if (v > 0 && v < 65536) g_mqtt_port = v; }
void motion_cfg_mqtt_user(const char *v) { CPY(g_mqtt_user, v); }
void motion_cfg_mqtt_pass(const char *v) { CPY(g_mqtt_pass, v); }
void motion_cfg_mqtt_topic(const char *v){ CPY(g_mqtt_topic, v); }
void motion_cfg_snap(int v)              { g_snap_en = v ? 1 : 0; }
void motion_cfg_sound_en(int v)          { g_sound_en = v ? 1 : 0; }
void motion_cfg_sound_lang(const char *v){ CPY(g_sound_lang, v); }
void motion_cfg_tg_en(int v)             { g_tg_en = v ? 1 : 0; }
int         motion_cfg_get_tg_en(void)   { return g_tg_en; }
void motion_cfg_tg_token(const char *v)  { CPY(g_tg_token, v); }
void motion_cfg_tg_chat(const char *v)   { CPY(g_tg_chat, v); }
void motion_cfg_tg_caption(const char *v){ CPY(g_tg_caption, v); }
const char *motion_cfg_get_tg_token(void)  { return g_tg_token; }
const char *motion_cfg_get_tg_chat(void)   { return g_tg_chat; }
const char *motion_cfg_get_tg_caption(void){ return g_tg_caption; }
int         motion_cfg_get_sound_en(void){ return g_sound_en; }
const char *motion_cfg_get_sound_lang(void){ return g_sound_lang; }

const char *motion_cfg_get_webhook(void) { return g_webhook; }
int         motion_cfg_get_mqtt_en(void) { return g_mqtt_en; }
const char *motion_cfg_get_mqtt_host(void){ return g_mqtt_host; }
int         motion_cfg_get_mqtt_port(void){ return g_mqtt_port; }
const char *motion_cfg_get_mqtt_topic(void){ return g_mqtt_topic; }
int         motion_cfg_get_snap(void)    { return g_snap_en; }
const char *motion_cfg_get_name(void)    { return g_name; }
const char *motion_cfg_get_mqtt_user(void){ return g_mqtt_user; }
const char *motion_cfg_get_mqtt_pass(void){ return g_mqtt_pass; }

/* ---------------- tcp helper ---------------- */
static int tcp_connect(const char *host, int port, int timeout_s)
{
    char portstr[8]; snprintf(portstr, sizeof(portstr), "%d", port);
    struct addrinfo hints, *res = NULL, *rp;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) return -1;
    int fd = -1;
    for (rp = res; rp; rp = rp->ai_next) {
        fd = socket(rp->ai_family, rp->ai_socktype, 0);
        if (fd < 0) continue;
        struct timeval tv = { timeout_s, 0 };
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        if (connect(fd, rp->ai_addr, rp->ai_addrlen) == 0) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf; size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

/* ---------------- webhook (HTTP POST) ---------------- */
/* Parse http://host[:port]/path into parts. Returns 0 on success. */
static int parse_url(const char *url, char *host, size_t hcap, int *port, char *path, size_t pcap)
{
    if (strncmp(url, "http://", 7) != 0) return -1;
    const char *h = url + 7;
    const char *slash = strchr(h, '/');
    const char *colon = strchr(h, ':');
    const char *hostend = slash ? slash : h + strlen(h);
    if (colon && colon < hostend) {
        size_t hl = (size_t)(colon - h); if (hl >= hcap) hl = hcap - 1;
        memcpy(host, h, hl); host[hl] = 0;
        *port = atoi(colon + 1);
    } else {
        size_t hl = (size_t)(hostend - h); if (hl >= hcap) hl = hcap - 1;
        memcpy(host, h, hl); host[hl] = 0;
        *port = 80;
    }
    snprintf(path, pcap, "%s", slash ? slash : "/");
    return 0;
}

static void do_webhook(const char *url, int on, time_t t)
{
    char host[120], path[160]; int port = 80;
    if (parse_url(url, host, sizeof(host), &port, path, sizeof(path)) != 0) return;
    char iso[32]; struct tm lt; localtime_r(&t, &lt);
    strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%S", &lt);
    char body[220];
    int blen = snprintf(body, sizeof(body),
        "{\"camera\":\"%s\",\"motion\":%s,\"time\":\"%s\"}",
        motion_cfg_get_name(), on ? "true" : "false", iso);
    char req[512];
    int rlen = snprintf(req, sizeof(req),
        "POST %s HTTP/1.0\r\nHost: %s\r\nContent-Type: application/json\r\n"
        "Content-Length: %d\r\nConnection: close\r\n\r\n%s",
        path, host, blen, body);
    int fd = tcp_connect(host, port, 4);
    if (fd < 0) { fprintf(stderr, "[notify] webhook connect %s:%d failed\n", host, port); return; }
    write_all(fd, req, (size_t)rlen);
    close(fd);
    fprintf(stderr, "[notify] webhook sent (motion=%d)\n", on);
}

/* ---------------- minimal MQTT 3.1.1 publisher ---------------- */
static int mqtt_remlen(unsigned char *out, int len)   /* encode remaining length */
{
    int n = 0;
    do { unsigned char b = len % 128; len /= 128; if (len) b |= 0x80; out[n++] = b; } while (len);
    return n;
}
static int mqtt_putstr(unsigned char *p, const char *s)
{
    int l = (int)strlen(s);
    p[0] = (l >> 8) & 0xff; p[1] = l & 0xff;
    memcpy(p + 2, s, l);
    return l + 2;
}

/* Device-unique suffix for the MQTT client-id: the interface MAC (hex, no
 * separators). A client-id must be unique per broker — using only the PID
 * (as before) collides when two cameras happen to start ipcd at the same PID,
 * and the broker then kicks one of them into a connect/disconnect loop.
 * Falls back to the PID only if no MAC can be read. */
static void mqtt_dev_suffix(char *out, size_t cap)
{
    const char *ifs[] = { "wlan0", "eth0", "ra0", NULL };
    for (int i = 0; ifs[i]; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/sys/class/net/%s/address", ifs[i]);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char raw[32] = {0};
        char *got = fgets(raw, sizeof(raw), f);
        fclose(f);
        if (!got) continue;
        size_t o = 0;
        for (size_t k = 0; raw[k] && o + 1 < cap; k++) {
            char c = raw[k];
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                (c >= 'A' && c <= 'F')) out[o++] = c;
        }
        out[o] = 0;
        if (o >= 12 && strcmp(out, "000000000000") != 0) return;  /* real MAC */
    }
    snprintf(out, cap, "%ld", (long)getpid());   /* fallback */
}

static void do_mqtt(int on)
{
    char host[80], user[64], pass[64], topic[120]; int port;
    pthread_mutex_lock(&g_lock);
    snprintf(host, sizeof(host), "%s", g_mqtt_host);
    snprintf(user, sizeof(user), "%s", g_mqtt_user);
    snprintf(pass, sizeof(pass), "%s", g_mqtt_pass);
    snprintf(topic, sizeof(topic), "%s", g_mqtt_topic);
    port = g_mqtt_port;
    pthread_mutex_unlock(&g_lock);
    if (!host[0]) return;

    int fd = tcp_connect(host, port, 4);
    if (fd < 0) { fprintf(stderr, "[notify] mqtt connect %s:%d failed\n", host, port); return; }

    /* CONNECT */
    unsigned char vh[400]; int n = 0;
    n += mqtt_putstr(vh + n, "MQTT");          /* protocol name */
    vh[n++] = 0x04;                            /* protocol level 3.1.1 */
    int cf = 0x02;                             /* clean session */
    if (user[0]) cf |= 0x80;
    if (user[0] && pass[0]) cf |= 0x40;
    vh[n++] = (unsigned char)cf;
    vh[n++] = 0x00; vh[n++] = 0x3c;            /* keepalive 60s */
    char ds[16]; mqtt_dev_suffix(ds, sizeof(ds));
    char cid[48]; snprintf(cid, sizeof(cid), "ipcd-%s", ds);
    n += mqtt_putstr(vh + n, cid);
    if (user[0]) n += mqtt_putstr(vh + n, user);
    if (user[0] && pass[0]) n += mqtt_putstr(vh + n, pass);
    unsigned char hdr[8]; int hl;
    unsigned char rl[4]; int rln = mqtt_remlen(rl, n);
    hdr[0] = 0x10; memcpy(hdr + 1, rl, rln); hl = 1 + rln;
    if (write_all(fd, hdr, hl) || write_all(fd, vh, n)) { close(fd); return; }

    /* Validate CONNACK: type 0x20, return code 0 = accepted. A rejected
     * connection (bad credentials, not authorized) must NOT be reported as a
     * successful publish. The socket has a 4 s recv timeout from tcp_connect,
     * so this read can't block forever. */
    unsigned char ack[4];
    ssize_t ar = read(fd, ack, sizeof(ack));
    if (ar != 4 || ack[0] != 0x20 || ack[3] != 0) {
        fprintf(stderr, "[notify] mqtt CONNACK rejected/short (rc=%d)\n",
                ar == 4 ? ack[3] : -1);
        close(fd);
        return;
    }

    /* PUBLISH (QoS0, retained) */
    const char *payload = on ? "ON" : "OFF";
    n = 0;
    n += mqtt_putstr(vh + n, topic);
    int plen = (int)strlen(payload);
    memcpy(vh + n, payload, plen); n += plen;
    rln = mqtt_remlen(rl, n);
    hdr[0] = 0x30 | 0x01;                      /* PUBLISH | retain */
    memcpy(hdr + 1, rl, rln); hl = 1 + rln;
    if (write_all(fd, hdr, hl) || write_all(fd, vh, n)) {
        fprintf(stderr, "[notify] mqtt publish write failed\n");
        close(fd);
        return;
    }

    /* DISCONNECT */
    unsigned char dc[2] = { 0xE0, 0x00 };
    write_all(fd, dc, 2);
    close(fd);
    /* QoS 0: the broker sends no PUBACK, so this confirms the bytes left the
     * socket after an accepted CONNACK, not guaranteed broker-side delivery. */
    fprintf(stderr, "[notify] mqtt published %s -> %s\n", payload, topic);
}

/* ---------------- snapshot to SD ---------------- */
static void do_snapshot(time_t t)
{
    char dir[80];
    pthread_mutex_lock(&g_lock); snprintf(dir, sizeof(dir), "%s", g_snap_dir); pthread_mutex_unlock(&g_lock);
    /* only if the SD is mounted */
    if (access("/tmp/sd", W_OK) != 0) { fprintf(stderr, "[notify] snapshot: no SD\n"); return; }
    char cmd[120]; snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", dir); (void)!system(cmd);
    uint8_t *buf = NULL; size_t len = 0;
    if (snapshot_get_jpeg(&buf, &len) != 0 || !buf) { fprintf(stderr, "[notify] snapshot: capture failed\n"); return; }
    char fn[160]; struct tm lt; localtime_r(&t, &lt);
    char ts[24]; strftime(ts, sizeof(ts), "%Y%m%d-%H%M%S", &lt);
    snprintf(fn, sizeof(fn), "%s/motion-%s.jpg", dir, ts);
    int fd = open(fn, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { write_all(fd, buf, len); close(fd); fprintf(stderr, "[notify] snapshot saved %s (%zu B)\n", fn, len); }
    free(buf);
}

/* ---------------- Telegram sendPhoto (over TLS) ---------------- */
/* POST the motion JPEG to api.telegram.org as multipart/form-data. The body is
 * sent in three writes (fields+photo-header, the JPEG, the trailer) so the
 * image is never copied into another buffer. Throttled to one photo per 30 s. */
static void do_telegram(time_t t, const char *token, const char *chat, const char *caption)
{
    static time_t last_send = 0;
    time_t now = time(NULL);
    if (now - last_send < 30) return;    /* min 30 s between Telegram photos */
    last_send = now;                     /* throttle attempts, not just sends */

    uint8_t *jpg = NULL; size_t jlen = 0;
    if (snapshot_get_jpeg(&jpg, &jlen) != 0 || !jpg || jlen == 0) {
        fprintf(stderr, "[notify] telegram: snapshot failed\n");
        return;
    }

    char cap[96];
    if (caption && caption[0]) {
        snprintf(cap, sizeof(cap), "%s", caption);
    } else {
        char name[40];
        pthread_mutex_lock(&g_lock); snprintf(name, sizeof(name), "%s", g_name); pthread_mutex_unlock(&g_lock);
        struct tm lt; localtime_r(&t, &lt);
        char ts[16]; strftime(ts, sizeof(ts), "%H:%M:%S", &lt);
        snprintf(cap, sizeof(cap), "Motion: %s %s", name, ts);
    }

    const char *BND = "----ipcdTgBoundary7x";
    char pro[640], epi[64];
    int plen = snprintf(pro, sizeof(pro),
        "--%s\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n%s\r\n"
        "--%s\r\nContent-Disposition: form-data; name=\"caption\"\r\n\r\n%s\r\n"
        "--%s\r\nContent-Disposition: form-data; name=\"photo\"; filename=\"motion.jpg\"\r\n"
        "Content-Type: image/jpeg\r\n\r\n", BND, chat, BND, cap, BND);
    int elen = snprintf(epi, sizeof(epi), "\r\n--%s--\r\n", BND);
    if (plen <= 0 || elen <= 0) { free(jpg); return; }
    size_t bodylen = (size_t)plen + jlen + (size_t)elen;

    char hdr[640];
    int hlen = snprintf(hdr, sizeof(hdr),
        "POST /bot%s/sendPhoto HTTP/1.1\r\nHost: api.telegram.org\r\n"
        "Content-Type: multipart/form-data; boundary=%s\r\n"
        "Content-Length: %zu\r\nConnection: close\r\n\r\n", token, BND, bodylen);
    if (hlen <= 0) { free(jpg); return; }

    tls_conn *c = tls_connect("api.telegram.org", 443, 10);
    if (!c) { free(jpg); return; }

    int ok = 0;
    if (tls_write_all(c, hdr, (size_t)hlen) == 0 &&
        tls_write_all(c, pro, (size_t)plen) == 0 &&
        tls_write_all(c, jpg, jlen) == 0 &&
        tls_write_all(c, epi, (size_t)elen) == 0) {
        char resp[512]; int n = tls_read(c, resp, sizeof(resp) - 1);
        if (n > 0) {
            resp[n] = 0;
            if (strstr(resp, " 200 ") || strstr(resp, "200 OK")) ok = 1;
            else fprintf(stderr, "[notify] telegram http: %.120s\n", resp);
        }
    }
    tls_close(c);
    free(jpg);
    fprintf(stderr, "[notify] telegram %s (%zu B)\n", ok ? "photo sent" : "send failed", jlen);
}

/* ---------------- voice announcement on motion ---------------- */
/* Play the selected-language G.711 clip on the speaker, paced in real time
 * so the audio-out ring buffer (~1 s) never overflows. Throttled so repeated
 * motion starts don't stack announcements. */
static void do_sound(void)
{
    char lang[8];
    pthread_mutex_lock(&g_lock);
    snprintf(lang, sizeof(lang), "%s", g_sound_lang);
    pthread_mutex_unlock(&g_lock);

    if (!audio_out_is_available()) return;

    static time_t last_play = 0;
    time_t now = time(NULL);
    if (now - last_play < 8) return;      /* min 8 s between announcements */
    last_play = now;

    const unsigned char *data = NULL; unsigned int len = 0;
    for (unsigned i = 0; i < MOTION_SOUNDS_N; i++)
        if (!strcmp(motion_sounds[i].lang, lang)) {
            data = motion_sounds[i].data; len = motion_sounds[i].len; break;
        }
    if (!data && MOTION_SOUNDS_N > 0) {   /* fall back to first language */
        data = motion_sounds[0].data; len = motion_sounds[0].len;
    }
    if (!data) return;

    /* 8 kHz µ-law: 800 bytes = 100 ms. Push a chunk, then sleep slightly
     * less than real time so the ring stays fed but never overflows. */
    unsigned int off = 0;
    while (off < len) {
        unsigned int chunk = (len - off > 800) ? 800 : (len - off);
        audio_out_push_g711(AUDIO_CODEC_G711U, data + off, chunk);
        off += chunk;
        usleep(90 * 1000);
    }
}

/* ---------------- worker ----------------
 * A single persistent worker drains a FIFO queue, so events are delivered in
 * the order they happened. The previous code spawned an independent detached
 * thread per event; a slow network could then let an older ON publish land
 * after a newer OFF, leaving the retained MQTT state stuck wrong. One ordered
 * worker also means do_sound()'s last_play is touched by only one thread, so
 * no data race there either. */
struct job { int on; time_t t; };

#define MOTION_Q_MAX 8
static struct job      g_mq[MOTION_Q_MAX];
static int             g_mq_head = 0, g_mq_tail = 0, g_mq_count = 0;
static int             g_mq_started = 0;
static pthread_t       g_mq_tid;
static pthread_mutex_t g_mq_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_mq_cv   = PTHREAD_COND_INITIALIZER;

static void process_job(const struct job *j)
{
    char webhook[200]; int mqtt_en, snap_en, sound_en;
    char tg_token[64], tg_chat[32], tg_caption[80];
    pthread_mutex_lock(&g_lock);
    snprintf(webhook, sizeof(webhook), "%s", g_webhook);
    mqtt_en = g_mqtt_en; snap_en = g_snap_en; sound_en = g_sound_en;
    snprintf(tg_token, sizeof(tg_token), "%s", g_tg_token);
    snprintf(tg_chat, sizeof(tg_chat), "%s", g_tg_chat);
    snprintf(tg_caption, sizeof(tg_caption), "%s", g_tg_caption);
    pthread_mutex_unlock(&g_lock);

    if (webhook[0]) do_webhook(webhook, j->on, j->t);
    if (mqtt_en)    do_mqtt(j->on);
    if (snap_en && j->on) do_snapshot(j->t);   /* snapshot on motion START only */
    if (sound_en && j->on) do_sound();         /* announce on motion START only */
    if (g_tg_en && tg_token[0] && tg_chat[0] && j->on)   /* Telegram on motion START only */
        do_telegram(j->t, tg_token, tg_chat, tg_caption);
}

static void *motion_worker_loop(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_mq_lock);
        while (g_mq_count == 0) pthread_cond_wait(&g_mq_cv, &g_mq_lock);
        struct job j = g_mq[g_mq_head];
        g_mq_head = (g_mq_head + 1) % MOTION_Q_MAX;
        g_mq_count--;
        pthread_mutex_unlock(&g_mq_lock);
        process_job(&j);
    }
    return NULL;
}

void motion_notify(int on)
{
    /* nothing to do? skip */
    if (!g_webhook[0] && !g_mqtt_en && !g_snap_en && !g_sound_en &&
        !(g_tg_en && g_tg_token[0] && g_tg_chat[0])) return;

    pthread_mutex_lock(&g_mq_lock);
    if (!g_mq_started) {
        if (pthread_create(&g_mq_tid, NULL, motion_worker_loop, NULL) == 0) {
            pthread_detach(g_mq_tid);
            g_mq_started = 1;
        }
    }
    if (g_mq_started) {
        if (g_mq_count == MOTION_Q_MAX) {   /* full: drop oldest, keep latest state */
            g_mq_head = (g_mq_head + 1) % MOTION_Q_MAX;
            g_mq_count--;
        }
        g_mq[g_mq_tail].on = on;
        g_mq[g_mq_tail].t  = time(NULL);
        g_mq_tail = (g_mq_tail + 1) % MOTION_Q_MAX;
        g_mq_count++;
        pthread_cond_signal(&g_mq_cv);
    }
    pthread_mutex_unlock(&g_mq_lock);
}

/* HA MQTT discovery: publish a retained binary_sensor config once at boot so
 * Home Assistant auto-creates the motion sensor. Best-effort. */
void motion_notify_init(void)
{
    /* HA discovery is published by the persistent MQTT subscriber below, so
     * every entity carries an availability topic and a shared device block.
     * Nothing to do here. */
}

/* ================= persistent MQTT subscriber / HA device =============
 * One long-lived connection that turns the camera into a full Home
 * Assistant device via MQTT discovery:
 *   - a Last-Will makes it show online / offline,
 *   - switches / number / selects / sensors / a button are auto-created,
 *   - <base>/<entity>/set commands are applied and state is published back,
 *   - live sensors (motion level, Wi-Fi RSSI, uptime) refresh on a heartbeat.
 * Detection itself always runs; the arm switch only gates the ACTIONS.
 * Reconnects on drop. */
static int       g_sub_run = 0;
static pthread_t g_sub_tid;
static int       g_sub_started = 0;

/* Publish a string to a topic on an open connection. Sub-thread only. */
static int mqtt_pub(int fd, const char *topic, const char *payload, int retain)
{
    static unsigned char vh[1200];
    int n = 0;
    n += mqtt_putstr(vh + n, topic);
    int pl = (int)strlen(payload);
    if (n + pl > (int)sizeof(vh)) return -1;
    memcpy(vh + n, payload, pl); n += pl;
    unsigned char hdr[8], rl[4]; int rln = mqtt_remlen(rl, n);
    hdr[0] = 0x30 | (retain ? 0x01 : 0x00);
    memcpy(hdr + 1, rl, rln);
    if (write_all(fd, hdr, 1 + rln) || write_all(fd, vh, n)) return -1;
    return 0;
}

/* ---- small read-only state sources ---- */
static int get_wifi_rssi(void)        /* signal level in dBm, 0 if unknown */
{
    FILE *f = fopen("/proc/net/wireless", "r");
    if (!f) return 0;
    char line[160]; int rssi = 0;
    while (fgets(line, sizeof(line), f)) {
        char *c = strchr(line, ':');
        if (!c) continue;
        int status; float link, level;
        if (sscanf(c + 1, "%d %f %f", &status, &link, &level) >= 3) {
            rssi = (int)level; break;
        }
    }
    fclose(f);
    return rssi;
}
static long get_uptime(void)
{
    FILE *f = fopen("/proc/uptime", "r");
    if (!f) return 0;
    double up = 0; if (fscanf(f, "%lf", &up) != 1) up = 0;
    fclose(f);
    return (long)up;
}

/* Retained state of every switch / number / select. */
static void sub_publish_states(int fd, const char *base)
{
    char t[180], v[32];
    snprintf(t, sizeof(t), "%s/md_armed/state", base);
    mqtt_pub(fd, t, motion_get_armed() ? "ON" : "OFF", 1);
    snprintf(t, sizeof(t), "%s/mo_sound_en/state", base);
    mqtt_pub(fd, t, motion_cfg_get_sound_en() ? "ON" : "OFF", 1);
    snprintf(t, sizeof(t), "%s/osd_enable/state", base);
    mqtt_pub(fd, t, osd_cfg_get_enable() ? "ON" : "OFF", 1);
    snprintf(t, sizeof(t), "%s/md_threshold/state", base);
    snprintf(v, sizeof(v), "%d", motion_get_threshold());
    mqtt_pub(fd, t, v, 1);
    snprintf(t, sizeof(t), "%s/mo_sound_lang/state", base);
    mqtt_pub(fd, t, motion_cfg_get_sound_lang(), 1);
    snprintf(t, sizeof(t), "%s/daynight/state", base);
    { ir_mode_t m = ir_get_mode();
      mqtt_pub(fd, t, m == IR_MODE_AUTO ? "auto"
                    : m == IR_MODE_FORCE_NIGHT ? "night" : "day", 1); }
}

/* Live sensors (not retained). */
static void sub_publish_sensors(int fd, const char *base)
{
    char t[180], v[32];
    snprintf(t, sizeof(t), "%s/motion_level/state", base);
    snprintf(v, sizeof(v), "%d", motion_get_level_peak());
    mqtt_pub(fd, t, v, 0);
    snprintf(t, sizeof(t), "%s/wifi_rssi/state", base);
    snprintf(v, sizeof(v), "%d", get_wifi_rssi());
    mqtt_pub(fd, t, v, 0);
    snprintf(t, sizeof(t), "%s/uptime/state", base);
    snprintf(v, sizeof(v), "%ld", get_uptime());
    mqtt_pub(fd, t, v, 0);
}

/* Publish one discovery config; device block + availability shared by all. */
static void pub_disc(int fd, const char *name, const char *base,
                     const char *comp, const char *obj, const char *body)
{
    static char dt[200], pl[820], dev[260];
    snprintf(dev, sizeof(dev),
        "\"avty_t\":\"%s/availability\","
        "\"dev\":{\"ids\":[\"ipcd_%s\"],\"name\":\"%s\",\"mf\":\"GC3-FullFW\","
        "\"mdl\":\"GNCC GC3\",\"sw\":\"%s\"}", base, name, name, IPCD_VERSION);
    snprintf(dt, sizeof(dt), "homeassistant/%s/%s_%s/config", comp, name, obj);
    snprintf(pl, sizeof(pl), "{%s,%s}", body, dev);
    mqtt_pub(fd, dt, pl, 1);
}

static void sub_publish_discovery(int fd, const char *name, const char *base)
{
    static char b[520];
    snprintf(b, sizeof(b),
        "\"name\":\"Motion\",\"uniq_id\":\"%s_motion\",\"dev_cla\":\"motion\","
        "\"stat_t\":\"%s\",\"pl_on\":\"ON\",\"pl_off\":\"OFF\"", name, base);
    pub_disc(fd, name, base, "binary_sensor", "motion", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Motion detection\",\"uniq_id\":\"%s_md_armed\","
        "\"cmd_t\":\"%s/md_armed/set\",\"stat_t\":\"%s/md_armed/state\","
        "\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"ic\":\"mdi:motion-sensor\"", name, base, base);
    pub_disc(fd, name, base, "switch", "md_armed", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Voice announcement\",\"uniq_id\":\"%s_sound\","
        "\"cmd_t\":\"%s/mo_sound_en/set\",\"stat_t\":\"%s/mo_sound_en/state\","
        "\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"ic\":\"mdi:bullhorn\"", name, base, base);
    pub_disc(fd, name, base, "switch", "mo_sound_en", b);

    snprintf(b, sizeof(b),
        "\"name\":\"On-screen display\",\"uniq_id\":\"%s_osd\","
        "\"cmd_t\":\"%s/osd_enable/set\",\"stat_t\":\"%s/osd_enable/state\","
        "\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"ic\":\"mdi:format-text\"", name, base, base);
    pub_disc(fd, name, base, "switch", "osd_enable", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Motion threshold\",\"uniq_id\":\"%s_thr\","
        "\"cmd_t\":\"%s/md_threshold/set\",\"stat_t\":\"%s/md_threshold/state\","
        "\"min\":1,\"max\":1000,\"step\":1,\"mode\":\"slider\",\"ic\":\"mdi:tune\"", name, base, base);
    pub_disc(fd, name, base, "number", "md_threshold", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Day/Night\",\"uniq_id\":\"%s_daynight\","
        "\"cmd_t\":\"%s/daynight/set\",\"stat_t\":\"%s/daynight/state\","
        "\"options\":[\"auto\",\"day\",\"night\"],\"ic\":\"mdi:theme-light-dark\"", name, base, base);
    pub_disc(fd, name, base, "select", "daynight", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Announcement language\",\"uniq_id\":\"%s_lang\","
        "\"cmd_t\":\"%s/mo_sound_lang/set\",\"stat_t\":\"%s/mo_sound_lang/state\","
        "\"options\":[\"de\",\"en\",\"fr\",\"es\",\"it\",\"nl\"],\"ic\":\"mdi:translate\"", name, base, base);
    pub_disc(fd, name, base, "select", "mo_sound_lang", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Motion level\",\"uniq_id\":\"%s_level\","
        "\"stat_t\":\"%s/motion_level/state\",\"stat_cla\":\"measurement\","
        "\"ic\":\"mdi:motion-sensor\"", name, base);
    pub_disc(fd, name, base, "sensor", "motion_level", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Wi-Fi signal\",\"uniq_id\":\"%s_rssi\","
        "\"stat_t\":\"%s/wifi_rssi/state\",\"dev_cla\":\"signal_strength\","
        "\"unit_of_meas\":\"dBm\",\"stat_cla\":\"measurement\","
        "\"entity_category\":\"diagnostic\"", name, base);
    pub_disc(fd, name, base, "sensor", "wifi_rssi", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Uptime\",\"uniq_id\":\"%s_uptime\","
        "\"stat_t\":\"%s/uptime/state\",\"unit_of_meas\":\"s\","
        "\"dev_cla\":\"duration\",\"entity_category\":\"diagnostic\"", name, base);
    pub_disc(fd, name, base, "sensor", "uptime", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Firmware\",\"uniq_id\":\"%s_fw\",\"stat_t\":\"%s/fw_version/state\","
        "\"entity_category\":\"diagnostic\",\"ic\":\"mdi:chip\"", name, base);
    pub_disc(fd, name, base, "sensor", "fw_version", b);

    snprintf(b, sizeof(b),
        "\"name\":\"Reboot\",\"uniq_id\":\"%s_reboot\",\"cmd_t\":\"%s/reboot/set\","
        "\"dev_cla\":\"restart\",\"entity_category\":\"config\",\"ic\":\"mdi:restart\"", name, base);
    pub_disc(fd, name, base, "button", "reboot", b);

    /* firmware version is static → publish once (retained) */
    { char t[180]; snprintf(t, sizeof(t), "%s/fw_version/state", base);
      mqtt_pub(fd, t, IPCD_VERSION, 1); }
}

/* Apply one <base>/<key>/set command. Returns 1 if a reboot was triggered. */
static int sub_apply_cmd(int fd, const char *base, const char *availt,
                         const char *key, const char *val)
{
    (void)base;
    int on  = (val[0] == 'O' || val[0] == 'o') && (val[1] == 'N' || val[1] == 'n');
    if      (!strcmp(key, "md_armed"))     { motion_set_armed(on); cfg_set_key("md_armed", on ? "1" : "0"); }
    else if (!strcmp(key, "mo_sound_en"))  { motion_cfg_sound_en(on); cfg_set_key("mo_sound_en", on ? "1" : "0"); }
    else if (!strcmp(key, "osd_enable"))   { osd_cfg_enable(on); cfg_set_key("osd_enable", on ? "1" : "0"); }
    else if (!strcmp(key, "md_threshold")) { int tv = atoi(val); if (tv > 0 && tv <= 1000) { motion_set_threshold(tv); cfg_set_key("md_threshold", val); } }
    else if (!strcmp(key, "mo_sound_lang")){ if (val[0]) { motion_cfg_sound_lang(val); cfg_set_key("mo_sound_lang", val); } }
    else if (!strcmp(key, "daynight"))     { ir_set_mode(!strcmp(val, "night") ? IR_MODE_FORCE_NIGHT : !strcmp(val, "day") ? IR_MODE_OFF : IR_MODE_AUTO); }
    else if (!strcmp(key, "reboot"))       { mqtt_pub(fd, availt, "offline", 1); sync(); sleep(1); reboot(RB_AUTOBOOT); return 1; }
    return 0;
}

static void *mqtt_sub_thread(void *arg)
{
    (void)arg;
    while (g_sub_run) {
        char host[80], user[64], pass[64], name[40], topic[120]; int port, en;
        pthread_mutex_lock(&g_lock);
        en = g_mqtt_en;
        snprintf(host, sizeof(host), "%s", g_mqtt_host);
        snprintf(user, sizeof(user), "%s", g_mqtt_user);
        snprintf(pass, sizeof(pass), "%s", g_mqtt_pass);
        snprintf(name, sizeof(name), "%s", g_name);
        snprintf(topic, sizeof(topic), "%s", g_mqtt_topic);
        port = g_mqtt_port;
        pthread_mutex_unlock(&g_lock);

        if (!en || !host[0]) { sleep(5); continue; }

        char availt[140]; snprintf(availt, sizeof(availt), "%s/availability", topic);
        char subf[160];   snprintf(subf,   sizeof(subf),   "%s/+/set", topic);

        int fd = tcp_connect(host, port, 4);
        if (fd < 0) { sleep(5); continue; }

        /* CONNECT, keepalive 60 s, with Last-Will availability=offline (retained) */
        unsigned char vh[700]; int n = 0;
        n += mqtt_putstr(vh + n, "MQTT"); vh[n++] = 0x04;
        int cf = 0x02 | 0x04 | 0x20;                 /* clean + will + will-retain (will QoS 0) */
        if (user[0]) cf |= 0x80; if (user[0] && pass[0]) cf |= 0x40;
        vh[n++] = (unsigned char)cf; vh[n++] = 0x00; vh[n++] = 0x3c;
        char ds[16]; mqtt_dev_suffix(ds, sizeof(ds));
        char cid[48]; snprintf(cid, sizeof(cid), "ipcd-sub-%s", ds);
        n += mqtt_putstr(vh + n, cid);
        n += mqtt_putstr(vh + n, availt);            /* will topic   */
        n += mqtt_putstr(vh + n, "offline");         /* will message */
        if (user[0]) n += mqtt_putstr(vh + n, user);
        if (user[0] && pass[0]) n += mqtt_putstr(vh + n, pass);
        unsigned char hdr[8], rl[4]; int rln = mqtt_remlen(rl, n);
        hdr[0] = 0x10; memcpy(hdr + 1, rl, rln);
        if (write_all(fd, hdr, 1 + rln) || write_all(fd, vh, n)) { close(fd); sleep(5); continue; }
        unsigned char ack[4];
        if (read(fd, ack, 4) != 4 || ack[0] != 0x20 || ack[3] != 0) { close(fd); sleep(5); continue; }

        /* SUBSCRIBE to <topic>/+/set, packet id 1, QoS 0 */
        n = 0; vh[n++] = 0x00; vh[n++] = 0x01;
        n += mqtt_putstr(vh + n, subf); vh[n++] = 0x00;
        rln = mqtt_remlen(rl, n); hdr[0] = 0x82; memcpy(hdr + 1, rl, rln);
        if (write_all(fd, hdr, 1 + rln) || write_all(fd, vh, n)) { close(fd); sleep(5); continue; }

        /* online + full discovery + initial states */
        mqtt_pub(fd, availt, "online", 1);
        sub_publish_discovery(fd, name, topic);
        sub_publish_states(fd, topic);
        sub_publish_sensors(fd, topic);
        fprintf(stderr, "[notify] HA MQTT device ready (%s, availability + %s/+/set)\n", name, topic);

        /* read loop, ~30 s idle tick → ping + refresh live sensors */
        struct timeval tv = { .tv_sec = 30, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        int alive = 1;
        while (g_sub_run && alive) {
            pthread_mutex_lock(&g_lock);
            int still = g_mqtt_en && !strcmp(host, g_mqtt_host) && port == g_mqtt_port;
            pthread_mutex_unlock(&g_lock);
            if (!still) break;

            unsigned char b0;
            ssize_t r = recv(fd, &b0, 1, 0);
            if (r == 0) { alive = 0; break; }
            if (r < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    unsigned char ping[2] = { 0xC0, 0x00 };
                    if (write_all(fd, ping, 2)) { alive = 0; break; }
                    /* Re-publish retained states too, so a value changed from
                     * the web UI (e.g. md_threshold) propagates to HA within a
                     * heartbeat instead of only on reconnect. */
                    sub_publish_states(fd, topic);
                    sub_publish_sensors(fd, topic);   /* heartbeat */
                    continue;
                }
                if (errno == EINTR) continue;
                alive = 0; break;
            }
            int rem = 0, mult = 1, k = 0; unsigned char rb;
            do {
                if (recv(fd, &rb, 1, 0) != 1) { alive = 0; break; }
                rem += (rb & 0x7f) * mult; mult *= 128;
            } while ((rb & 0x80) && ++k < 4);
            if (!alive) break;
            if (rem < 0 || rem > (int)sizeof(vh)) {
                while (rem > 0) { unsigned char junk[256];
                    ssize_t d = recv(fd, junk, rem > 256 ? 256 : rem, 0);
                    if (d <= 0) { alive = 0; break; } rem -= (int)d; }
                continue;
            }
            int got = 0;
            while (got < rem) {
                ssize_t d = recv(fd, vh + got, rem - got, 0);
                if (d <= 0) { alive = 0; break; } got += (int)d;
            }
            if (!alive) break;

            if ((b0 & 0xf0) == 0x30) {                 /* PUBLISH (QoS 0) */
                int tl = (vh[0] << 8) | vh[1];
                if (tl + 2 <= rem) {
                    char ptopic[180]; int cl = tl < 179 ? tl : 179;
                    memcpy(ptopic, vh + 2, cl); ptopic[cl] = 0;
                    const char *msg = (const char *)vh + 2 + tl;
                    int mlen = rem - 2 - tl;
                    char val[40]; int vl = mlen < 39 ? mlen : 39;
                    if (vl < 0) vl = 0;
                    memcpy(val, msg, vl); val[vl] = 0;

                    size_t blen = strlen(topic);
                    if (!strncmp(ptopic, topic, blen) && ptopic[blen] == '/') {
                        const char *kp = ptopic + blen + 1;
                        const char *sl = strrchr(kp, '/');
                        if (sl && !strcmp(sl, "/set")) {
                            char key[32]; int kl = (int)(sl - kp);
                            if (kl > 31) kl = 31; memcpy(key, kp, kl); key[kl] = 0;
                            if (sub_apply_cmd(fd, topic, availt, key, val)) { alive = 0; break; }
                            sub_publish_states(fd, topic);
                        }
                    }
                }
            }
        }
        close(fd);
        if (g_sub_run) sleep(3);
    }
    return NULL;
}

void motion_mqtt_start(void)
{
    if (g_sub_started) return;
    g_sub_run = 1;
    if (pthread_create(&g_sub_tid, NULL, mqtt_sub_thread, NULL) != 0) { g_sub_run = 0; return; }
    g_sub_started = 1;
}
