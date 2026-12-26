/*
 * http_srv.c — embedded HTTP/1.1 server.
 *
 * Endpoints:
 *   GET  /                    → web_get("index.html")
 *   GET  /stats               → web_get("stats.html")
 *   GET  /config              → web_get("config.html")
 *   GET  /api/status          → small JSON: state + ssid + ip + ir_*
 *   GET  /api/stats           → big JSON: stats_to_json()
 *   GET  /api/scan            → JSON list of nearby networks
 *   POST /api/save            → form-urlencoded ssid + psk → wifi.conf
 *   POST /api/ir              → form-urlencoded mode=auto|off|night
 *   GET  /api/config          → JSON of current capture config
 *   POST /api/config          → form-urlencoded fields → /etc/config/ipcd.conf
 *   GET  /favicon.ico         → 204 (avoid log spam)
 *
 * Captive-portal hooks redirect to /.
 *
 * Threading: one accept loop, one detached thread per connection.
 * Bodies are small (we cap at 4 KiB).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/reboot.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

#include <dirent.h>
#include "ipcd.h"
#include "recorder.h"
#include "nas.h"
#include "jsonesc.h"

/* ---------------------------------------------------------------- */
/* Capture restart helper                                           */
/*                                                                  */
/* capture_stop() joins the supervisor + RTSP threads, consuming   */
/* 20-30 KB of stack in sub-frames. Connection threads have only   */
/* 64 KB of stack, so we can't call it inline without risking a    */
/* stack overflow (Chrome shows ERR_CONNECTION_RESET). Instead we  */
/* dispatch the stop/start sequence to this detached thread, which */
/* runs on the default (full) stack. It leaves the connection alone, */
/* so the HTTP response goes out as usual. */
static void *capture_restart_thread(void *arg)
{
    (void)arg;
    fprintf(stderr, "[http] async capture restart starting\n");
    stats_sampler_stop();
    if (capture_restart() == 0)
        stats_sampler_start();
    fprintf(stderr, "[http] async capture restart done\n");
    return NULL;
}

/* Can the RTSP server bind this port, or does something else (this web */
/* server, dropbear) listen on it? */
static int rtsp_port_free(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 1;   /* can't tell */
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {0};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons((uint16_t)port);
    int ok = bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0;
    close(fd);
    return ok;
}

/* ---------------------------------------------------------------- */
/* HTTP helpers                                                     */
/* ---------------------------------------------------------------- */
static ssize_t writeall(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) { if (errno == EINTR) continue; return -1; }  /* incl. timeout */
        if (n == 0) return -1;                                   /* never progresses */
        p += n; len -= (size_t)n;
    }
    return 0;
}

/* Non-blocking check whether the peer has closed, for loops (MJPEG) that may go
 * long stretches without writing and so can't rely on send() to notice. */
static int peer_gone(int fd)
{
    char c;
    ssize_t r = recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    if (r == 0) return 1;                                        /* orderly close */
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;  /* open */
    if (r < 0) return 1;                                         /* hard error */
    return 0;                                                    /* unexpected data: still up */
}

static void send_response(int fd, int code, const char *reason,
                          const char *ctype, const void *body, size_t blen,
                          const char *extra_headers)
{
    char hdr[384];
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n"
        "%s"
        "\r\n",
        code, reason, ctype, blen,
        extra_headers ? extra_headers : "");
    writeall(fd, hdr, (size_t)n);
    if (blen) writeall(fd, body, blen);
}

static void send_text(int fd, int code, const char *reason, const char *body)
{
    send_response(fd, code, reason, "text/plain; charset=utf-8",
                  body, strlen(body), NULL);
}

static void send_json(int fd, const char *json)
{
    send_response(fd, 200, "OK", "application/json",
                  json, strlen(json), NULL);
}

/* json_escape() lives in jsonesc.c so it can be unit-tested on a host. Every
 * /api string field that can hold user-entered text must pass through it so a
 * stray quote or newline can't break the JSON or inject structure. */

static void send_redirect(int fd, const char *location)
{
    char buf[256];
    int n = snprintf(buf, sizeof(buf),
        "HTTP/1.1 302 Found\r\n"
        "Location: %s\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n\r\n",
        location);
    writeall(fd, buf, (size_t)n);
}

static void send_204(int fd)
{
    const char resp[] =
        "HTTP/1.1 204 No Content\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n\r\n";
    writeall(fd, resp, sizeof(resp) - 1);
}

/* Pull a header value out of a raw request buffer. The caller passes
 * the start of the request (which still contains the request line +
 * all headers, NUL-terminated). Returns 0 if found, fills *out with
 * a heap-free trimmed copy. Returns -1 if not present.
 *
 * Case-insensitive on the name. We don't handle multi-line/folded
 * headers (RFC obsolete since 2014, browsers and curl don't do it). */
static int get_header(const char *req, const char *name,
                      char *out, size_t cap)
{
    if (!req || !name || !out || cap == 0) return -1;
    out[0] = 0;
    size_t nlen = strlen(name);
    const char *p = strstr(req, "\r\n");
    if (!p) return -1;
    p += 2; /* skip request line */

    while (*p && !(p[0] == '\r' && p[1] == '\n')) {
        const char *eol = strstr(p, "\r\n");
        if (!eol) break;
        if ((size_t)(eol - p) > nlen + 1 &&
            strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            const char *v = p + nlen + 1;
            while (*v == ' ' || *v == '\t') v++;
            size_t L = (size_t)(eol - v);
            if (L >= cap) L = cap - 1;
            memcpy(out, v, L);
            out[L] = 0;
            /* Trim trailing whitespace (some clients leave a space) */
            while (L > 0 && (out[L-1] == ' ' || out[L-1] == '\t'))
                out[--L] = 0;
            return 0;
        }
        p = eol + 2;
    }
    return -1;
}

/* Send 401 Unauthorized with a fresh Digest challenge. */
static void send_401(int fd)
{
    char chal[256];
    size_t cl = auth_make_challenge(chal, sizeof(chal));
    if (cl == 0) {
        send_text(fd, 500, "ERR", "auth challenge failed\n");
        return;
    }
    char extra[320];
    snprintf(extra, sizeof(extra), "WWW-Authenticate: %s\r\n", chal);
    const char body[] = "401 Unauthorized\n";
    send_response(fd, 401, "Unauthorized", "text/plain; charset=utf-8",
                  body, sizeof(body) - 1, extra);
}

/* Decide whether a given path needs auth in the current netmgr state.
 *
 * The captive-portal endpoints (/, /api/save, /api/scan, the
 * generate_204 family) must stay open while we're in AP_MODE — the
 * whole point of AP_MODE is letting an unconfigured user finish
 * the wifi setup, and we can't ask them for a password they haven't
 * set yet. Everything else gets the standard treatment. */
static int path_requires_auth(const char *method, const char *path)
{
    /* ONVIF endpoints carry their own WS-Security auth in the SOAP
     * body — they MUST NOT be gated by HTTP Digest, otherwise
     * clients that authenticate via UsernameToken get 401 before
     * their SOAP envelope is even parsed. The onvif dispatcher
     * runs onvif_check_ws_security() itself. */
    if (!strncmp(path, "/onvif/", 7)) return 0;

    /* favicon: always free, browser noise. */
    if (!strcmp(path, "/favicon.ico")) return 0;

    /* In AP mode, the wifi-setup flow is open. We allow the index
     * page, scan + save, and the captive-portal probes. */
    if (g_get_state() == PCS_AP_MODE) {
        if (!strcmp(path, "/") || !strncmp(path, "/?", 2)) return 0;
        if (!strcmp(path, "/api/scan")) return 0;
        if (!strcmp(path, "/api/save")) return 0;
        if (!strcmp(path, "/api/status")) return 0;
        if (strstr(path, "generate_204") || strstr(path, "gen_204") ||
            strstr(path, "hotspot-detect") || strstr(path, "ncsi.txt") ||
            strstr(path, "connecttest")) return 0;
    }

    /* /api/auth GET is open when no creds are set yet (otherwise
     * the user couldn't bootstrap auth from a fresh install). The
     * POST is *not* open in that case — we still want a plausible
     * actor to be the one setting it. We handle that nuance inside
     * the route itself, not here, so this returns 1 unconditionally
     * for /api/auth GET when creds *are* configured. */
    if (!strcmp(path, "/api/auth") && !strcmp(method, "GET") &&
        !auth_is_configured()) {
        return 0;
    }
    if (!strcmp(path, "/api/auth") && !strcmp(method, "POST") &&
        !auth_is_configured()) {
        /* First-time setup: anyone on the LAN can claim the camera.
         * Same trust model as a brand-new wifi router's admin
         * password — first one wins. We log it loudly. */
        return 0;
    }

    return 1;
}

/* ---------------------------------------------------------------- */
/* form-urlencoded parser                                           */
/* ---------------------------------------------------------------- */
static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Length-bounded percent-decode: decode exactly in[0..inlen) into out (cap),
 * stopping at the output cap. The limit is the decoded output size, so a value
 * whose *encoded* form is long (lots of %XX / UTF-8) is no longer clipped by a
 * fixed pre-decode buffer. */
/* Per-request accumulator so a config endpoint can report a persistence
 * failure instead of answering {"ok":true} after a cfg_set_key() that failed
 * (e.g. a full CONFIG partition). Thread-local: each connection runs on its own
 * thread, so concurrent requests don't clobber each other's flag. Reset it at
 * the start of a handler, then use cfg_put() in place of cfg_set_key(). */
static __thread int g_save_err;
static int cfg_put(const char *key, const char *val)
{
    int rc = cfg_set_key(key, val);
    if (rc != 0) g_save_err = 1;
    return rc;
}

static void urldecode_n(const char *in, size_t inlen, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < inlen && o + 1 < cap; ) {
        if (in[i] == '+') { out[o++] = ' '; i++; }
        else if (in[i] == '%' && i + 2 < inlen) {
            int h = hexv(in[i+1]), l = hexv(in[i+2]);
            if (h >= 0 && l >= 0) { out[o++] = (char)((h << 4) | l); i += 3; }
            else { out[o++] = in[i++]; }
        }
        else out[o++] = in[i++];
    }
    out[o] = 0;
}

static void urldecode(const char *in, char *out, size_t cap)
{
    urldecode_n(in, strlen(in), out, cap);
}

static int form_get(const char *body, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    const char *p = body;
    while (*p) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1;
            const char *amp = strchr(v, '&');
            size_t L = amp ? (size_t)(amp - v) : strlen(v);
            /* Decode the field span directly, bounded by the output cap — no
             * fixed pre-decode buffer that would clip long encoded values. */
            urldecode_n(v, L, out, cap);
            return 0;
        }
        const char *amp = strchr(p, '&');
        if (!amp) break;
        p = amp + 1;
    }
    out[0] = 0;
    return -1;
}

/* ---------------------------------------------------------------- */
/* Serve a web asset (HTML/CSS/JS) by name                          */
/* ---------------------------------------------------------------- */
static void serve_asset(int fd, const char *name)
{
    struct web_asset_buf buf;
    if (web_get(name, &buf) != 0) {
        send_text(fd, 404, "Not Found", "asset not found\n");
        return;
    }
    send_response(fd, 200, "OK", buf.ctype, buf.data, buf.len, NULL);
    web_release(&buf);
}

/* A recording file name is safe iff it is a bare basename of [0-9A-Za-z._-],
 * contains no "..", and ends in ".ts". Guards the /rec/ download + delete
 * handlers against path traversal. */
static int rec_name_ok(const char *n)
{
    size_t l = n ? strlen(n) : 0;
    if (l < 4 || l > 48) return 0;
    if (strcmp(n + l - 3, ".ts") != 0) return 0;
    if (strstr(n, "..")) return 0;
    for (size_t i = 0; i < l; i++) {
        char c = n[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
              (c >= 'a' && c <= 'z') || c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

/* Build the full path for a recording. Continuous segments (name starts with
 * "cont-") live under rec/cont/, motion clips under rec/motion/. The caller
 * must have validated the name with rec_name_ok() first. */
static void rec_fullpath(const char *name, char *out, size_t sz)
{
    const char *sub = (strncmp(name, "cont-", 5) == 0) ? "cont" : "motion";
    snprintf(out, sz, "/tmp/sd/rec/%s/%s", sub, name);
}

/* ---------------------------------------------------------------- */
/* Talkback: streaming body handler                                 */
/*                                                                  */
/* Audio backchannel POSTs can send megabytes per minute; we can't  */
/* buffer the whole body in RAM. This function reads body bytes     */
/* in chunks straight from the socket and pushes them to            */
/* audio_out as they arrive.                                        */
/*                                                                  */
/* The codec is selected from the URL query (?codec=g711u|g711a|    */
/* pcm) — defaults to g711u, which is the most common choice for    */
/* low-bandwidth talkback. Content-Type is informational, we trust  */
/* the codec parameter.                                             */
/*                                                                  */
/* The function consumes content_len bytes from the socket          */
/* (anything pre-buffered in `prebuf` first), then sends a 200 OK   */
/* once done. If the client closes early, we send 200 too — partial */
/* audio is fine.                                                   */
/* ---------------------------------------------------------------- */
/* write() all bytes to a regular file fd (writeall() above is for sockets:
 * it uses send() and would fail with ENOTSOCK on a file). Returns 0 ok. */
static int file_write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (n == 0) return -1;
        p += n; len -= (size_t)n;
    }
    return 0;
}

/* Reboot the camera shortly after the HTTP response has been flushed. */
static void reboot_later(void)
{
    pid_t p = fork();
    if (p == 0) {
        setsid();
        sleep(1); sync(); sync();
        reboot(RB_AUTOBOOT);
        _exit(0);
    }
}

/* Firmware update: stream the uploaded APP image straight to the SD card as
 * /tmp/sd/app.sqsh4, verify it, then reboot. The boot-time updater
 * (S05autoupdate) flashes it with read-back verify BEFORE the watchdog is
 * armed — the safe path, no live mtd7 flash, no watchdog contention. */
static void handle_fwupdate(int fd, const char *path,
                            const uint8_t *prebuf, size_t prebuf_len,
                            long content_len)
{
    /* Upload a GC3-FullFW update package (update.gc3fw): a tar with the image,
     * a manifest (target=rootfs|app|full) and SHA256SUMS. We stage it on the SD
     * card, verify its sha256 right here (reject a bad upload before any reboot),
     * then reboot — S05autoupdate re-verifies, unpacks and flashes the target. */
    (void)path;
    const char *stage  = "/tmp/sd/update.gc3fw";
    const char *tmp    = "/tmp/sd/update.gc3fw.part";
    const long  max_sz = 9L * 1024 * 1024;   /* full package ~8 MB + overhead */

    if (access("/tmp/sd", W_OK) != 0) {
        send_text(fd, 503, "No SD",
            "No writable SD card. A firmware update is staged on the SD card and "
            "flashed on the next boot, so an SD card must be inserted.\n");
        return;
    }
    int of = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (of < 0) { send_text(fd, 500, "ERR", "cannot write to SD\n"); return; }

    unsigned char head[4]; size_t headn = 0;
    long total = 0;
    #define FW_TAKE(p,l) do { const unsigned char *_b=(p); size_t _l=(l); \
        for (size_t _i=0;_i<_l && headn<4;_i++) head[headn++]=_b[_i]; \
        if (file_write_all(of,_b,_l)!=0) { close(of); unlink(tmp); \
            send_text(fd,500,"ERR","write failed\n"); return; } \
        total += (long)_l; } while(0)

    if (prebuf_len > 0) FW_TAKE(prebuf, prebuf_len);

    struct timeval tv = { .tv_sec = 30, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    long remaining = (content_len > 0) ? content_len - total : -1;
    unsigned char chunk[4096];
    while (remaining != 0) {
        size_t want = sizeof(chunk);
        if (remaining > 0 && (long)want > remaining) want = (size_t)remaining;
        ssize_t n = recv(fd, chunk, want, 0);
        if (n <= 0) break;
        FW_TAKE(chunk, (size_t)n);
        if (remaining > 0) remaining -= n;
    }
    #undef FW_TAKE
    close(of);

    (void)head; (void)headn;
    if (total < 4096 || total > max_sz) {
        unlink(tmp);
        send_text(fd, 400, "Bad package", "Rejected: wrong size for an update package.\n");
        return;
    }
    if (content_len > 0 && total != content_len) {
        unlink(tmp);
        send_text(fd, 400, "Incomplete", "Upload was truncated.\n");
        return;
    }
    /* End-to-end integrity: unpack to RAM and check SHA256SUMS before we commit
     * to a reboot. The boot-time updater verifies again; this just spares the
     * user a pointless reboot cycle on a corrupt upload. */
    if (system("rm -rf /tmp/fwchk && mkdir -p /tmp/fwchk && cd /tmp/fwchk && "
               "/bin/busybox tar xf /tmp/sd/update.gc3fw.part && "
               "/bin/busybox sha256sum -c SHA256SUMS >/dev/null 2>&1") != 0) {
        system("rm -rf /tmp/fwchk");
        unlink(tmp);
        send_text(fd, 400, "Bad package",
            "Rejected: package failed sha256 verification (corrupt or incomplete).\n");
        return;
    }
    system("rm -rf /tmp/fwchk");
    if (rename(tmp, stage) != 0) {
        unlink(tmp);
        send_text(fd, 500, "ERR", "could not stage package\n");
        return;
    }
    sync();
    fprintf(stderr, "[fw] staged %ld-byte package to %s — rebooting to flash\n", total, stage);
    send_text(fd, 200, "OK",
        "Package verified (sha256) and staged. The camera will reboot and flash it "
        "(read-back verify). Do not power off until it is back.\n");
    reboot_later();
}

static void handle_talkback(int fd, const char *path,
                            const uint8_t *prebuf, size_t prebuf_len,
                            long content_len)
{
    /* Parse codec from query string. */
    int codec = AUDIO_CODEC_G711U;
    const char *q = strchr(path, '?');
    if (q) {
        q++;
        if (strstr(q, "codec=g711a"))   codec = AUDIO_CODEC_G711A;
        else if (strstr(q, "codec=g711u")) codec = AUDIO_CODEC_G711U;
        else if (strstr(q, "codec=pcm"))   codec = AUDIO_CODEC_PCM;
    }

    if (!audio_out_is_available()) {
        send_text(fd, 503, "Service Unavailable",
            "speaker not available\n");
        return;
    }

    /* PCM feed with a 1-byte carry across reads. 16-bit samples can be
     * split across a recv() (or the header/body boundary); dropping the
     * odd byte would shift every following sample by one byte and turn
     * the rest of the stream into noise. We carry the leftover byte to
     * the next span and copy into an aligned buffer (the incoming
     * pointer may be odd-aligned, which ARM cannot read as int16). */
    uint8_t  carry = 0; int have_carry = 0;
    int16_t  sbuf[512];
    /* feed one byte span to the speaker in the selected codec */
    #define TB_FEED(p, len) do {                                           \
        const uint8_t *_b = (const uint8_t *)(p); size_t _n = (len);       \
        if (codec == AUDIO_CODEC_PCM) {                                    \
            size_t _o = 0;                                                 \
            if (have_carry && _n > 0) {                                    \
                int16_t _s; ((uint8_t *)&_s)[0] = carry;                   \
                ((uint8_t *)&_s)[1] = _b[0];                               \
                audio_out_push_pcm(&_s, 1); have_carry = 0; _o = 1;        \
            }                                                              \
            while ((_n - _o) >= 2) {                                       \
                size_t _take = (_n - _o) / 2; if (_take > 512) _take = 512;\
                memcpy(sbuf, _b + _o, _take * 2);                          \
                audio_out_push_pcm(sbuf, _take); _o += _take * 2;         \
            }                                                              \
            if (_o < _n) { carry = _b[_o]; have_carry = 1; }               \
        } else {                                                           \
            audio_out_push_g711(codec, _b, _n);                            \
        }                                                                  \
    } while (0)

    /* Push the prebuffered tail of the request that we already
     * read while accumulating headers. */
    size_t pushed = 0;
    if (prebuf_len > 0) { TB_FEED(prebuf, prebuf_len); pushed = prebuf_len; }

    /* Read remaining body in chunks. We use a small buffer to keep
     * memory usage tight, and because the audio decode loop is fine
     * with frequent small calls. Content-Length may be 0 (chunked
     * encoding — not supported here, treated as "read until close"). */
    uint8_t chunk[1024];
    size_t  remaining = (content_len > 0)
                          ? (size_t)content_len - pushed
                          : SIZE_MAX;

    /* Bump the recv timeout for the duration of the talkback —
     * the client may pace audio in real time, so blocking 30s on
     * a quiet stretch is fine. */
    struct timeval tv = { .tv_sec = 30, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    while (remaining > 0) {
        size_t want = remaining > sizeof(chunk) ? sizeof(chunk) : remaining;
        ssize_t n = recv(fd, chunk, want, 0);
        if (n <= 0) break;
        TB_FEED(chunk, (size_t)n);
        if (content_len > 0) remaining -= (size_t)n;
    }
    #undef TB_FEED

    /* Flush the ring tail so the last <20 ms of audio actually
     * reaches the speaker instead of waiting for an unrelated
     * future push to fill out a frame. */
    audio_out_flush();

    send_text(fd, 200, "OK", "talkback ended\n");
}

/* ---------------------------------------------------------------- */
/* Connection handler                                               */
/* ---------------------------------------------------------------- */
static void handle_conn(int fd)
{
    /* Buffer is sized for the largest single request we expect to
     * service in one go: ONVIF SOAP envelopes with a WS-Security
     * UsernameToken can run 1.5–2 KB; 8 KB is comfortable headroom.
     * Browser requests are far smaller. */
    char buf[8192];
    size_t total = 0;
    int header_done = 0;
    size_t header_len = 0;
    long content_len = 0;

    /* recv timeout: if the browser opens a TCP connection but
     * doesn't send anything (e.g. speculative preconnect that the
     * tab never used), we don't want this thread to sit on the
     * socket for 5+ seconds. 2s is plenty for a real request to
     * finish arriving over wifi. */
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    /* And a send timeout, so a client that stops reading (full socket buffer,
     * e.g. an abandoned MJPEG stream) can't park a thread on a blocked send()
     * forever. 10 s is generous for a real slow link but bounds a dead one. */
    struct timeval stv = { .tv_sec = 10, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));

    /* Phase 1: read until end-of-headers, regardless of body size. */
    while (total < sizeof(buf) - 1) {
        ssize_t n = recv(fd, buf + total, sizeof(buf) - 1 - total, 0);
        if (n <= 0) goto done;
        total += (size_t)n;
        buf[total] = 0;

        char *eoh = strstr(buf, "\r\n\r\n");
        if (eoh) {
            header_done = 1;
            header_len = (size_t)(eoh - buf) + 4;
            char *cl = strcasestr(buf, "Content-Length:");
            if (cl) {
                errno = 0;
                char *clend = NULL;
                long v = strtol(cl + 15, &clend, 10);
                /* Reject a missing, negative or out-of-range length rather than
                 * letting a negative value cast to a huge size_t below. */
                if (clend == cl + 15 || errno != 0 || v < 0) { goto done; }
                content_len = v;
            }
            break;
        }
    }
    if (!header_done) goto done;

    /* Extract method + path before we decide whether to keep
     * accumulating the body or hand off to a streaming handler. */
    char method[8] = {0}, path[256] = {0};
    sscanf(buf, "%7s %255s", method, path);

    /* /talkback is special: body can be megabytes. We hand off to
     * a streaming handler that reads from the socket directly,
     * after re-checking auth.
     *
     * (Auth re-check below is done before the handoff, so the
     * streaming handler doesn't have to redo the digest dance.) */
    int is_talkback = (!strcmp(method, "POST") &&
                       !strncmp(path, "/talkback", 9) &&
                       (path[9] == 0 || path[9] == '?'));

    /* Firmware upload is also streamed (image can be ~2.5 MB). */
    int is_fwupdate = (!strcmp(method, "POST") &&
                       !strncmp(path, "/api/fwupdate", 13) &&
                       (path[13] == 0 || path[13] == '?'));

    /* For non-streaming requests, finish reading the body into
     * `buf` if we haven't already. */
    if (!is_talkback && !is_fwupdate) {
        if (content_len > (long)(sizeof(buf) - 512)) goto done;
        while (total < header_len + (size_t)content_len) {
            ssize_t n = recv(fd, buf + total,
                             sizeof(buf) - 1 - total, 0);
            if (n <= 0) goto done;
            total += (size_t)n;
            buf[total] = 0;
        }
    }

    /* ---- auth gate ----
     * If a password has been set, every "interesting" endpoint
     * requires a valid Digest Authorization header. The exemption
     * list (captive portal, AP-mode setup, favicon) is handled by
     * path_requires_auth. */
    if (path_requires_auth(method, path)) {
        char authz[768];
        int have = (get_header(buf, "Authorization", authz, sizeof(authz)) == 0);
        auth_result_t ar = auth_http_check(have ? authz : NULL, method, path);
        if (ar != AUTH_OK) {
            send_401(fd);
            goto done;
        }
    }

    /* /talkback handoff: at this point we have headers + auth
     * passed, plus possibly some body bytes pre-buffered after
     * the headers. Forward the prebuf and then stream the rest. */
    if (is_talkback) {
        size_t prebuf_len = total - header_len;
        handle_talkback(fd, path,
                        (const uint8_t *)(buf + header_len),
                        prebuf_len, content_len);
        goto done;
    }
    if (is_fwupdate) {
        size_t prebuf_len = total - header_len;
        handle_fwupdate(fd, path, (const uint8_t *)(buf + header_len),
                        prebuf_len, content_len);
        goto done;
    }

    /* ---- routing ---- */
    int is_get  = !strcmp(method, "GET");
    int is_post = !strcmp(method, "POST");

    if (is_get && (!strcmp(path, "/") || !strncmp(path, "/?", 2))) {
        serve_asset(fd, "index.html");
    }
    else if (is_get && (!strcmp(path, "/stats") || !strcmp(path, "/stats.html"))) {
        serve_asset(fd, "stats.html");
    }
    else if (is_get && (!strcmp(path, "/config") || !strcmp(path, "/config.html"))) {
        serve_asset(fd, "config.html");
    }
    else if (is_get && (!strcmp(path, "/image") || !strcmp(path, "/image.html"))) {
        serve_asset(fd, "image.html");
    }
    else if (is_get && (!strcmp(path, "/mask") || !strcmp(path, "/mask.html"))) {
        serve_asset(fd, "mask.html");
    }
    else if (is_get && (!strcmp(path, "/motion") || !strcmp(path, "/motion.html"))) {
        serve_asset(fd, "motion.html");
    }
    else if (is_get && (!strcmp(path, "/rec") || !strcmp(path, "/rec.html"))) {
        serve_asset(fd, "rec.html");
    }
    else if (is_get && (!strcmp(path, "/osd") || !strcmp(path, "/osd.html"))) {
        serve_asset(fd, "osd.html");
    }
    else if (is_get && (!strcmp(path, "/talk") || !strcmp(path, "/talk.html"))) {
        serve_asset(fd, "talk.html");
    }
    else if (is_get && (!strcmp(path, "/auth") || !strcmp(path, "/auth.html"))) {
        serve_asset(fd, "auth.html");
    }
    else if (is_post && !strncmp(path, "/onvif/", 7)) {
        const char *body = buf + header_len;
        char host_hdr[80];
        if (get_header(buf, "Host", host_hdr, sizeof(host_hdr)) != 0) {
            host_hdr[0] = 0;
        }

        /* Use a heap buffer for the response — some ONVIF responses
         * (GetCapabilities, GetProfiles with both streams) are 4-6 KB.
         * 16 KB gives us plenty of headroom. */
        char *resp = malloc(16384);
        if (!resp) {
            send_text(fd, 500, "ERR", "out of memory\n");
            goto done;
        }
        size_t rlen = 0;

        /* Split path into path_only + query. Events subscriptions
         * encode the subscription token as ?token=... in the URL,
         * which we forward to the dispatcher. */
        char path_only[128];
        snprintf(path_only, sizeof(path_only), "%s", path);
        const char *query = "";
        char *q = strchr(path_only, '?');
        if (q) {
            *q = 0;
            query = q + 1;
        }

        if (onvif_dispatch(path_only, query, body, host_hdr,
                           resp, 16384, &rlen) != 0 || rlen == 0) {
            free(resp);
            send_text(fd, 500, "ERR", "onvif dispatch failed\n");
            goto done;
        }

        send_response(fd, 200, "OK",
                      "application/soap+xml; charset=utf-8",
                      resp, rlen, NULL);
        free(resp);
    }
    else if (is_get && !strcmp(path, "/snapshot.jpg")) {
        if (!snapshot_is_available()) {
            /* Capture is starting up, restarting, or sub stream is
             * disabled. Frigate's HTTP retry logic handles 503 with
             * Retry-After cleanly. */
            send_response(fd, 503, "Service Unavailable",
                          "text/plain; charset=utf-8",
                          "snapshot module not ready\n", 26,
                          "Retry-After: 2\r\n");
        } else {
            uint8_t *buf = NULL;
            size_t   len = 0;
            if (snapshot_get_jpeg(&buf, &len) == 0 && buf && len > 0) {
                send_response(fd, 200, "OK", "image/jpeg",
                              buf, len, NULL);
                free(buf);
            } else {
                send_text(fd, 503, "Service Unavailable",
                          "snapshot encode failed\n");
            }
        }
    }
    else if (is_get && !strcmp(path, "/stream.mjpg")) {
        /* Live preview: multipart/x-mixed-replace of JPEG frames.
         * Runs in this connection's own thread until the client goes
         * away (writeall returns < 0). ~5 fps keeps the load light. */
        const char *bnd = "ipcdframe";
        char hdr[256];
        int n = snprintf(hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: multipart/x-mixed-replace; boundary=%s\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n\r\n", bnd);
        if (writeall(fd, hdr, (size_t)n) < 0) goto done;
        int no_frame_ms = 0;   /* give up a stream that never produces frames */
        for (;;) {
            /* When no frame is flowing we never call writeall, so a vanished
             * client would otherwise never be noticed and this thread (= one
             * connection slot) would spin forever. Probe the socket, and cap
             * the total no-frame wait. */
            if (!snapshot_is_available()) {
                if (peer_gone(fd)) break;
                if ((no_frame_ms += 300) > 15000) break;
                usleep(300 * 1000); continue;
            }
            uint8_t *buf = NULL; size_t len = 0;
            /* Fresh frames (<=120 ms old) so slider changes show up fast,
             * without disturbing the 1 s cache /snapshot.jpg relies on. */
            if (snapshot_get_jpeg_ex(&buf, &len, 120) != 0 || !buf || !len) {
                if (peer_gone(fd)) break;
                if ((no_frame_ms += 120) > 15000) break;
                usleep(120 * 1000); continue;
            }
            no_frame_ms = 0;
            char part[160];
            int pn = snprintf(part, sizeof(part),
                "--%s\r\nContent-Type: image/jpeg\r\n"
                "Content-Length: %zu\r\n\r\n", bnd, len);
            int ok = writeall(fd, part, (size_t)pn) >= 0
                  && writeall(fd, buf, len) >= 0
                  && writeall(fd, "\r\n", 2) >= 0;
            free(buf);
            if (!ok) break;
            usleep(130 * 1000);
        }
    }
    else if (is_get && !strcmp(path, "/api/image")) {
        int br = 0, co = 0, fl = 0;
        isp_ctl_get(&br, &co, &fl);
        char json[96];
        snprintf(json, sizeof(json),
            "{\"brightness\":%d,\"contrast\":%d,\"flip\":%d}", br, co, fl);
        send_json(fd, json);
    }
    else if (is_post && !strcmp(path, "/api/image")) {
        g_save_err = 0;   /* BUG-017: track config-save failures */
        const char *body = buf + header_len;
        char v[16];
        if (form_get(body, "brightness", v, sizeof(v)) == 0 && v[0]) {
            isp_ctl_set_brightness(atoi(v)); cfg_put("img_brightness", v);
        }
        if (form_get(body, "contrast", v, sizeof(v)) == 0 && v[0]) {
            isp_ctl_set_contrast(atoi(v)); cfg_put("img_contrast", v);
        }
        if (form_get(body, "flip", v, sizeof(v)) == 0 && v[0]) {
            isp_ctl_set_flip(atoi(v)); cfg_put("img_flip", v);
        }
        isp_ctl_apply();
        if (g_save_err) send_text(fd, 500, "ERR", "save failed\n"); else send_json(fd, "{\"ok\":true}");
    }
    else if (is_get && !strcmp(path, "/api/mask")) {
        char json[512];
        mask_to_json(json, sizeof(json));
        send_json(fd, json);
    }
    else if (is_post && !strcmp(path, "/api/mask")) {
        g_save_err = 0;   /* BUG-017: track config-save failures */
        const char *body = buf + header_len;
        char zones[256] = "";
        form_get(body, "zones", zones, sizeof(zones));   /* empty = clear all */
        mask_set_from_list(zones);
        char csv[256];
        mask_to_csv(csv, sizeof(csv));
        cfg_put("mask", csv[0] ? csv : "");
        if (g_save_err) send_text(fd, 500, "ERR", "save failed\n"); else send_json(fd, "{\"ok\":true}");
    }
    else if (is_get && !strcmp(path, "/api/motion")) {
        char json[1280];
        char e_name[160], e_wh[320], e_mhost[160], e_muser[160], e_mtopic[200];
        char e_lang[32], e_chat[96], e_cap[200], e_zones[320];
        json_escape(e_name,  sizeof(e_name),  motion_cfg_get_name());
        json_escape(e_wh,    sizeof(e_wh),    motion_cfg_get_webhook());
        json_escape(e_mhost, sizeof(e_mhost), motion_cfg_get_mqtt_host());
        json_escape(e_muser, sizeof(e_muser), motion_cfg_get_mqtt_user());
        json_escape(e_mtopic,sizeof(e_mtopic),motion_cfg_get_mqtt_topic());
        json_escape(e_lang,  sizeof(e_lang),  motion_cfg_get_sound_lang());
        json_escape(e_chat,  sizeof(e_chat),  motion_cfg_get_tg_chat());
        json_escape(e_cap,   sizeof(e_cap),   motion_cfg_get_tg_caption());
        json_escape(e_zones, sizeof(e_zones), motion_zones_get());
        snprintf(json, sizeof(json),
            "{\"state\":%d,\"threshold\":%d,\"name\":\"%s\",\"webhook\":\"%s\","
            "\"mqtt_en\":%d,\"mqtt_host\":\"%s\",\"mqtt_port\":%d,"
            "\"mqtt_user\":\"%s\",\"mqtt_topic\":\"%s\",\"snap\":%d,"
            "\"zones\":\"%s\",\"level\":%d,\"cell_thr\":%d,"
            "\"sound_en\":%d,\"sound_lang\":\"%s\","
            "\"tg_en\":%d,\"tg_chat\":\"%s\",\"tg_caption\":\"%s\",\"tg_set\":%d,\"armed\":%d,"
            "\"sched_en\":%d,\"sched_start\":%d,\"sched_end\":%d,\"sched_days\":%d,\"sched_active\":%d}",
            motion_get_state(), motion_get_threshold(),
            e_name, e_wh,
            motion_cfg_get_mqtt_en(), e_mhost,
            motion_cfg_get_mqtt_port(), e_muser,
            e_mtopic, motion_cfg_get_snap(),
            e_zones, motion_get_level(), motion_get_cell_thr(),
            motion_cfg_get_sound_en(), e_lang,
            motion_cfg_get_tg_en(),
            e_chat, e_cap,
            motion_cfg_get_tg_token()[0] ? 1 : 0,
            motion_get_armed(),
            motion_sched_get_enable(), motion_sched_get_start(),
            motion_sched_get_end(), motion_sched_get_days(), motion_sched_active());
        send_json(fd, json);
    }
    else if (is_post && !strcmp(path, "/api/motion")) {
        g_save_err = 0;   /* BUG-017: track config-save failures */
        const char *body = buf + header_len;
        char v[208];
        if (form_get(body, "threshold", v, sizeof(v)) == 0 && v[0]) {
            motion_set_threshold(atoi(v)); cfg_put("md_threshold", v);
        }
        if (form_get(body, "cell_thr", v, sizeof(v)) == 0 && v[0]) {
            motion_set_cell_thr(atoi(v)); cfg_put("md_cell_thr", v);
        }
        if (form_get(body, "name", v, sizeof(v)) == 0) {
            motion_cfg_name(v); cfg_put("mo_name", v);
        }
        if (form_get(body, "webhook", v, sizeof(v)) == 0) {
            motion_cfg_webhook(v); cfg_put("mo_webhook", v);
        }
        if (form_get(body, "mqtt_en", v, sizeof(v)) == 0 && v[0]) {
            motion_cfg_mqtt_en(atoi(v)); cfg_put("mo_mqtt_en", v);
        }
        if (form_get(body, "mqtt_host", v, sizeof(v)) == 0) {
            motion_cfg_mqtt_host(v); cfg_put("mo_mqtt_host", v);
        }
        if (form_get(body, "mqtt_port", v, sizeof(v)) == 0 && v[0]) {
            motion_cfg_mqtt_port(atoi(v)); cfg_put("mo_mqtt_port", v);
        }
        if (form_get(body, "mqtt_user", v, sizeof(v)) == 0) {
            motion_cfg_mqtt_user(v); cfg_put("mo_mqtt_user", v);
        }
        if (form_get(body, "mqtt_pass", v, sizeof(v)) == 0 && v[0]) {
            motion_cfg_mqtt_pass(v); cfg_put("mo_mqtt_pass", v);
        }
        if (form_get(body, "mqtt_topic", v, sizeof(v)) == 0) {
            motion_cfg_mqtt_topic(v); cfg_put("mo_mqtt_topic", v);
        }
        if (form_get(body, "snap", v, sizeof(v)) == 0 && v[0]) {
            motion_cfg_snap(atoi(v)); cfg_put("mo_snap", v);
        }
        if (form_get(body, "zones", v, sizeof(v)) == 0) {
            motion_zones_set(v); cfg_put("md_zones", v);
        }
        if (form_get(body, "sound_en", v, sizeof(v)) == 0 && v[0]) {
            motion_cfg_sound_en(atoi(v)); cfg_put("mo_sound_en", v);
        }
        if (form_get(body, "sound_lang", v, sizeof(v)) == 0 && v[0]) {
            motion_cfg_sound_lang(v); cfg_put("mo_sound_lang", v);
        }
        /* Telegram: only overwrite the token when a new one is supplied, so
         * saving the form with the token field left blank keeps the stored
         * one (the UI never echoes the secret back). chat/caption clear-able. */
        if (form_get(body, "tg_en", v, sizeof(v)) == 0 && v[0]) {
            motion_cfg_tg_en(atoi(v)); cfg_put("mo_tg_en", v);
        }
        if (form_get(body, "tg_token", v, sizeof(v)) == 0 && v[0]) {
            motion_cfg_tg_token(v); cfg_put("mo_tg_token", v);
        }
        if (form_get(body, "tg_chat", v, sizeof(v)) == 0) {
            motion_cfg_tg_chat(v); cfg_put("mo_tg_chat", v);
        }
        if (form_get(body, "tg_caption", v, sizeof(v)) == 0) {
            motion_cfg_tg_caption(v); cfg_put("mo_tg_caption", v);
        }
        if (form_get(body, "armed", v, sizeof(v)) == 0 && v[0]) {
            motion_set_armed(atoi(v)); cfg_put("md_armed", v);
        }
        if (form_get(body, "sched_en", v, sizeof(v)) == 0 && v[0]) {
            motion_sched_set_enable(atoi(v)); cfg_put("mo_sched_en", v);
        }
        if (form_get(body, "sched_start", v, sizeof(v)) == 0 && v[0]) {
            motion_sched_set_start(atoi(v)); cfg_put("mo_sched_start", v);
        }
        if (form_get(body, "sched_end", v, sizeof(v)) == 0 && v[0]) {
            motion_sched_set_end(atoi(v)); cfg_put("mo_sched_end", v);
        }
        if (form_get(body, "sched_days", v, sizeof(v)) == 0 && v[0]) {
            motion_sched_set_days(atoi(v)); cfg_put("mo_sched_days", v);
        }
        if (g_save_err) send_text(fd, 500, "ERR", "save failed\n"); else send_json(fd, "{\"ok\":true}");
    }
    else if (is_get && !strcmp(path, "/api/rec/config")) {
        char json[280];
        snprintf(json, sizeof(json),
                 "{\"enable\":%d,\"pre\":%d,\"post\":%d,\"audio\":%d,\"audio_active\":%d,"
                 "\"cont\":%d,\"cont_seg\":%d,\"cont_active\":%d,"
                 "\"sd\":%d,\"free_mb\":%lu,\"recording\":%d}",
                 recorder_get_enable(), recorder_get_pre(), recorder_get_post(),
                 recorder_get_audio(), recorder_audio_active(),
                 recorder_get_cont(), recorder_get_cont_seg(), recorder_cont_active(),
                 recorder_sd_present(), recorder_sd_free_mb(), recorder_is_recording());
        send_json(fd, json);
    }
    else if (is_post && !strcmp(path, "/api/rec/config")) {
        g_save_err = 0;
        const char *body = buf + header_len;
        char v[64];
        if (form_get(body, "enable", v, sizeof(v)) == 0 && v[0]) {
            recorder_set_enable(atoi(v)); cfg_put("rec_enable", v);
        }
        if (form_get(body, "pre", v, sizeof(v)) == 0 && v[0]) {
            recorder_set_pre(atoi(v)); cfg_put("rec_pre", v);
        }
        if (form_get(body, "post", v, sizeof(v)) == 0 && v[0]) {
            recorder_set_post(atoi(v)); cfg_put("rec_post", v);
        }
        if (form_get(body, "audio", v, sizeof(v)) == 0 && v[0]) {
            recorder_set_audio(atoi(v)); cfg_put("rec_audio", v);
        }
        if (form_get(body, "cont", v, sizeof(v)) == 0 && v[0]) {
            recorder_set_cont(atoi(v)); cfg_put("rec_cont", v);
        }
        if (form_get(body, "cont_seg", v, sizeof(v)) == 0 && v[0]) {
            recorder_set_cont_seg(atoi(v)); cfg_put("rec_cont_seg", v);
        }
        if (g_save_err) send_text(fd, 500, "ERR", "save failed\n"); else send_json(fd, "{\"ok\":true}");
    }
    else if (is_get && !strcmp(path, "/api/nas/config")) {
        char json[640];
        /* Atomic snapshot — no mutable globals read while building the JSON.
         * The password is never echoed back; the UI shows a placeholder and
         * only sends a new value when the field changes. Free-text fields are
         * JSON-escaped so a quote/newline can't break the response. */
        nas_info_t ni; nas_get_info(&ni);
        char eh[160], eu[160], ed[320], es[160];
        json_escape(eh, sizeof(eh), ni.host);
        json_escape(eu, sizeof(eu), ni.user);
        json_escape(ed, sizeof(ed), ni.dir);
        json_escape(es, sizeof(es), ni.status);
        snprintf(json, sizeof(json),
                 "{\"enable\":%d,\"host\":\"%s\",\"port\":%d,\"user\":\"%s\","
                 "\"dir\":\"%s\",\"has_pass\":%d,\"motion\":%d,\"cont\":%d,"
                 "\"connected\":%d,\"uploaded\":%lu,\"status\":\"%s\"}",
                 ni.enable, eh, ni.port, eu,
                 ed, ni.has_pass, ni.motion, ni.cont,
                 ni.connected, ni.uploaded, es);
        send_json(fd, json);
    }
    else if (is_post && !strcmp(path, "/api/nas/config")) {
        g_save_err = 0;
        const char *body = buf + header_len;
        char v[160];
        if (form_get(body, "enable", v, sizeof(v)) == 0 && v[0]) { nas_set_enable(atoi(v)); cfg_put("nas_enable", v); }
        if (form_get(body, "host",   v, sizeof(v)) == 0) { nas_set_host(v); cfg_put("nas_host", v); }
        if (form_get(body, "port",   v, sizeof(v)) == 0 && v[0]) { nas_set_port(atoi(v)); cfg_put("nas_port", v); }
        if (form_get(body, "user",   v, sizeof(v)) == 0) { nas_set_user(v); cfg_put("nas_user", v); }
        /* only overwrite the password when a non-empty value is supplied */
        if (form_get(body, "pass",   v, sizeof(v)) == 0 && v[0]) { nas_set_pass(v); cfg_put("nas_pass", v); }
        if (form_get(body, "dir",    v, sizeof(v)) == 0) { nas_set_dir(v); cfg_put("nas_dir", v); }
        if (form_get(body, "motion", v, sizeof(v)) == 0 && v[0]) { nas_set_motion(atoi(v)); cfg_put("nas_motion", v); }
        if (form_get(body, "cont",   v, sizeof(v)) == 0 && v[0]) { nas_set_cont(atoi(v)); cfg_put("nas_cont", v); }
        if (g_save_err) send_text(fd, 500, "ERR", "save failed\n"); else send_json(fd, "{\"ok\":true}");
    }
    else if (is_get && !strcmp(path, "/api/rec/list")) {
        /* JSON: [{"name","size","mtime"}...], newest handling left to the UI */
        char *json = malloc(16384);
        if (!json) { send_text(fd, 500, "ERR", "oom\n"); return 0; }
        size_t off = 0;
        off += snprintf(json + off, 16384 - off, "[");
        int first = 1;
        const char *dirs[2] = { "/tmp/sd/rec/motion", "/tmp/sd/rec/cont" };
        const char *cats[2] = { "motion", "cont" };
        for (int di = 0; di < 2; di++) {
            DIR *d = opendir(dirs[di]);
            if (!d) continue;
            struct dirent *e;
            while ((e = readdir(d)) && off < 15500) {
                if (!rec_name_ok(e->d_name)) continue;
                char p[200]; snprintf(p, sizeof(p), "%s/%s", dirs[di], e->d_name);
                struct stat st;
                if (stat(p, &st) != 0) continue;
                off += snprintf(json + off, 16384 - off,
                    "%s{\"name\":\"%s\",\"size\":%ld,\"mtime\":%ld,\"cat\":\"%s\"}",
                    first ? "" : ",", e->d_name, (long)st.st_size, (long)st.st_mtime, cats[di]);
                first = 0;
            }
            closedir(d);
        }
        off += snprintf(json + off, 16384 - off, "]");
        send_json(fd, json);
        free(json);
    }
    else if (is_post && !strcmp(path, "/api/rec/delete")) {
        const char *body = buf + header_len;
        char name[64];
        if (form_get(body, "name", name, sizeof(name)) == 0 && rec_name_ok(name)) {
            char p[200]; rec_fullpath(name, p, sizeof(p));
            if (unlink(p) == 0) send_json(fd, "{\"ok\":true}");
            else send_text(fd, 404, "Not Found", "no such clip\n");
        } else {
            send_text(fd, 400, "Bad Request", "bad name\n");
        }
    }
    else if (is_get && !strncmp(path, "/rec/", 5)) {
        const char *name = path + 5;
        if (!rec_name_ok(name)) { send_text(fd, 400, "Bad Request", "bad name\n"); return 0; }
        char p[200]; rec_fullpath(name, p, sizeof(p));
        int rf = open(p, O_RDONLY);
        if (rf < 0) { send_text(fd, 404, "Not Found", "no such clip\n"); return 0; }
        struct stat st; fstat(rf, &st);
        char hdr[256];
        int hn = snprintf(hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\nContent-Type: video/mp2t\r\n"
            "Content-Length: %ld\r\nAccept-Ranges: none\r\n"
            "Content-Disposition: inline; filename=\"%s\"\r\nConnection: close\r\n\r\n",
            (long)st.st_size, name);
        /* Stream from the heap: connection threads have only 64 KB of stack,
         * so a large on-stack buffer here overflows it and resets the socket
         * (which breaks both the download and the in-page player). */
        size_t CB = 16384;
        char *cbuf = malloc(CB);
        if (cbuf && writeall(fd, hdr, (size_t)hn) == 0) {   /* writeall: 0 = ok */
            ssize_t cn;
            while ((cn = read(rf, cbuf, CB)) > 0) {
                if (writeall(fd, cbuf, (size_t)cn) != 0) break;   /* 0 = all sent */
            }
        }
        free(cbuf);
        close(rf);
    }
    else if (is_get && !strcmp(path, "/api/osd")) {
        char json[640];
        char e_oname[200], e_ofmt[128], e_otz[96];
        json_escape(e_oname, sizeof(e_oname), osd_cfg_get_name());
        json_escape(e_ofmt,  sizeof(e_ofmt),  osd_cfg_get_format());
        json_escape(e_otz,   sizeof(e_otz),   osd_cfg_get_tz());
        snprintf(json, sizeof(json),
            "{\"enable\":%d,\"time_enable\":%d,\"name_enable\":%d,"
            "\"name\":\"%s\",\"name_top\":%d,\"format\":\"%s\","
            "\"x\":%d,\"y\":%d,\"size\":%d,\"fg\":%d,\"bg\":%d,"
            "\"outline\":%d,\"tz\":\"%s\"}",
            osd_cfg_get_enable(), osd_cfg_get_time_enable(),
            osd_cfg_get_name_enable(), e_oname,
            osd_cfg_get_name_top(), e_ofmt,
            osd_cfg_get_x(), osd_cfg_get_y(), osd_cfg_get_size(),
            osd_cfg_get_fg(), osd_cfg_get_bg(),
            osd_cfg_get_outline(), e_otz);
        send_json(fd, json);
    }
    else if (is_post && !strcmp(path, "/api/osd")) {
        g_save_err = 0;   /* BUG-017: track config-save failures */
        const char *body = buf + header_len;
        char v[208];
        if (form_get(body, "enable", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_enable(atoi(v)); cfg_put("osd_enable", v);
        }
        if (form_get(body, "time_enable", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_time_enable(atoi(v)); cfg_put("osd_time_enable", v);
        }
        if (form_get(body, "name_enable", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_name_enable(atoi(v)); cfg_put("osd_name_enable", v);
        }
        if (form_get(body, "name", v, sizeof(v)) == 0) {
            osd_cfg_name(v); cfg_put("osd_name", v);
        }
        if (form_get(body, "name_top", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_name_top(atoi(v)); cfg_put("osd_name_top", v);
        }
        if (form_get(body, "format", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_format(v); cfg_put("osd_format", v);
        }
        if (form_get(body, "x", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_x(atoi(v)); cfg_put("osd_x", v);
        }
        if (form_get(body, "y", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_y(atoi(v)); cfg_put("osd_y", v);
        }
        if (form_get(body, "size", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_size(atoi(v)); cfg_put("osd_size", v);
        }
        if (form_get(body, "fg", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_fg(atoi(v)); cfg_put("osd_fg", v);
        }
        if (form_get(body, "outline", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_outline(atoi(v)); cfg_put("osd_outline", v);
        }
        if (form_get(body, "tz", v, sizeof(v)) == 0 && v[0]) {
            osd_cfg_tz(v); cfg_put("osd_tz", v);
        }
        if (g_save_err) send_text(fd, 500, "ERR", "save failed\n"); else send_json(fd, "{\"ok\":true}");
    }
    else if (is_post && !strcmp(path, "/api/reboot")) {
        send_json(fd, "{\"ok\":true,\"msg\":\"rebooting\"}");
        reboot_later();
    }
    else if (is_get && !strcmp(path, "/api/backup")) {
        int cf = open("/etc/config/ipcd.conf", O_RDONLY);
        if (cf < 0) { send_text(fd, 404, "Not Found", "no config\n"); }
        else {
            char cbuf[16384]; ssize_t cn = read(cf, cbuf, sizeof(cbuf)); close(cf);
            if (cn < 0) cn = 0;
            send_response(fd, 200, "OK", "text/plain; charset=utf-8",
                cbuf, (size_t)cn,
                "Content-Disposition: attachment; filename=\"ipcd.conf\"\r\n");
        }
    }
    else if (is_post && !strcmp(path, "/api/restore")) {
        const char *body = buf + header_len;
        size_t blen = total - header_len;
        /* sanity: non-empty, looks like key=value config, not huge */
        /* Upper bound coherent with the request buffer: a non-streaming body is
         * read into the 8192-byte buf (minus headroom), so anything larger
         * never arrives here anyway. Rejecting it explicitly is clearer than
         * the old 15000 limit, which the receive path could never deliver.
         * Real configs are a couple of KB, well under this. */
        if (blen < 4 || blen > 7168 || !memchr(body, '=', blen)) {
            send_text(fd, 400, "Bad config", "not a valid config file\n");
        } else {
            /* Atomic restore: cfg_restore_raw stages a .tmp, fsyncs and renames
             * under the shared config lock, so a failed or partial write never
             * truncates the live config and never races cfg_set_key. */
            if (cfg_restore_raw(body, blen) != 0) {
                send_text(fd, 500, "ERR", "write failed\n");
            } else {
                send_json(fd, "{\"ok\":true,\"msg\":\"restored, rebooting\"}");
                reboot_later();
            }
        }
    }
    else if (is_get && !strcmp(path, "/api/auth")) {
        char json[160]; char e_user[96];
        json_escape(e_user, sizeof(e_user), auth_get_user());
        snprintf(json, sizeof(json),
            "{\"configured\":%s,\"user\":\"%s\"}",
            auth_is_configured() ? "true" : "false",
            e_user);
        send_json(fd, json);
    }
    else if (is_post && !strcmp(path, "/api/auth")) {
        const char *body = buf + header_len;
        char user[40], pass[80];
        if (form_get(body, "user", user, sizeof(user)) != 0) user[0] = 0;
        if (form_get(body, "pass", pass, sizeof(pass)) != 0) pass[0] = 0;

        /* Empty pass + non-empty user = "disable auth". Empty user +
         * empty pass = "disable auth" too. Anything else: user is
         * mandatory. */
        if (pass[0] && !user[0]) {
            send_text(fd, 400, "Bad Request",
                "username required when password is set\n");
            goto done;
        }

        if (auth_set_creds(user, pass) != 0) {
            send_text(fd, 500, "ERR", "save failed\n");
            goto done;
        }

        /* The browser is still using the *old* session credentials in
         * its cached Authorization header. After this response the
         * next request will get a 401 with a fresh challenge under
         * the new realm/nonce, prompting the browser to re-ask. We
         * intentionally don't try to log the user in synchronously —
         * the round-trip would race the browser's cache anyway. */
        char resp[80];
        snprintf(resp, sizeof(resp),
            "{\"ok\":true,\"configured\":%s}",
            pass[0] ? "true" : "false");
        send_json(fd, resp);
    }
    else if (is_get && (strstr(path, "generate_204") || strstr(path, "gen_204") ||
              strstr(path, "hotspot-detect") || strstr(path, "ncsi.txt") ||
              strstr(path, "connecttest"))) {
        send_redirect(fd, "http://" AP_LOCAL_IP "/");
    }
    else if (is_get && !strcmp(path, "/favicon.ico")) {
        send_204(fd);
    }
    else if (is_get && !strcmp(path, "/api/status")) {
        char ip[16] = "";
        wifi_sta_has_ip(ip);
        pthread_mutex_lock(&G.mtx);
        char json[512]; char e_ssid[160];
        json_escape(e_ssid, sizeof(e_ssid), G.cfg.ssid);
        snprintf(json, sizeof(json),
            "{\"state\":\"%s\",\"ssid\":\"%s\",\"ip\":\"%s\","
            "\"configured\":%d,"
            "\"ir_mode\":%d,\"ir_level\":%d}",
            pc_state_name(G.st),
            e_ssid,
            ip,
            G.cfg.configured,
            (int)ir_get_mode(),
            ir_get_level());
        pthread_mutex_unlock(&G.mtx);
        send_json(fd, json);
    }
    else if (is_get && !strcmp(path, "/api/stats")) {
        /* Big JSON — up to ~3 KiB with both stream sparkline arrays. */
        char *json = malloc(8 * 1024);
        if (!json) { send_text(fd, 500, "ERR", "oom"); goto done; }
        size_t L = stats_to_json(json, 8 * 1024);
        if (L == 0) {
            free(json);
            send_text(fd, 500, "ERR", "stats serialization failed\n");
        } else {
            send_response(fd, 200, "OK", "application/json", json, L, NULL);
            free(json);
        }
    }
    else if (is_get && !strcmp(path, "/api/scan")) {
        char *json = malloc(16 * 1024);
        if (!json) { send_text(fd, 500, "ERR", "oom"); goto done; }
        wifi_sta_scan(json, 16 * 1024);
        send_json(fd, json);
        free(json);
    }
    else if (is_post && !strcmp(path, "/api/save")) {
        const char *body = buf + header_len;
        struct wifi_cfg cfg;
        memset(&cfg, 0, sizeof(cfg));
        if (form_get(body, "ssid", cfg.ssid, sizeof(cfg.ssid)) != 0 ||
            cfg.ssid[0] == 0) {
            send_text(fd, 400, "Bad Request", "missing ssid");
            goto done;
        }
        form_get(body, "psk", cfg.psk, sizeof(cfg.psk));
        cfg.configured = 1;

        if (wifi_cfg_save(&cfg) != 0) {
            send_text(fd, 500, "ERR", "save failed");
            goto done;
        }

        pthread_mutex_lock(&G.mtx);
        G.cfg = cfg;
        G.cfg_pending = 1;
        pthread_cond_signal(&G.cfg_pending_cv);
        pthread_mutex_unlock(&G.mtx);

        send_json(fd, "{\"ok\":true}");
    }
    else if (is_post && !strcmp(path, "/api/ir")) {
        const char *body = buf + header_len;
        char modev[16];
        if (form_get(body, "mode", modev, sizeof(modev)) != 0) {
            send_text(fd, 400, "Bad Request", "missing mode\n");
            goto done;
        }
        ir_mode_t m;
        if      (!strcmp(modev, "auto"))  m = IR_MODE_AUTO;
        else if (!strcmp(modev, "off"))   m = IR_MODE_OFF;
        else if (!strcmp(modev, "night")) m = IR_MODE_FORCE_NIGHT;
        else { send_text(fd, 400, "Bad Request", "bad mode\n"); goto done; }
        ir_set_mode(m);
        send_json(fd, "{\"ok\":true}");
    }
    else if (is_get && !strcmp(path, "/api/config")) {
        struct capture_cfg cfg;
        capture_cfg_get(&cfg);
        char json[1024];
        size_t L = ipcd_cfg_to_json(&cfg, json, sizeof(json));
        if (L == 0) {
            send_text(fd, 500, "ERR", "config serialization failed\n");
        } else {
            send_response(fd, 200, "OK", "application/json",
                          json, L, NULL);
        }
    }
    else if (is_post && !strcmp(path, "/api/config")) {
        /* Body is application/x-www-form-urlencoded with arbitrary
         * subset of keys. We start from the current config, overlay
         * only fields that the form actually carries, then decide
         * whether to persist + restart. */
        const char *body = buf + header_len;
        struct capture_cfg cur, next;
        capture_cfg_get(&cur);
        next = cur;

        char v[64];
        if (form_get(body, "fps", v, sizeof(v)) == 0 && v[0]) {
            int n = atoi(v);
            /* A saved value above the limit still comes back from the page
             * and counts as the limit, so it must not block saving. */
            if (n != cur.fps && (n < 1 || n > CAP_MAX_FPS)) {
                send_json(fd, "{\"ok\":false,\"error\":\"the frame rate goes from 1 to 30\"}");
                goto done;
            }
            next.fps = n;
        }
        if (form_get(body, "gop_sec", v, sizeof(v)) == 0 && v[0]) {
            int n = atoi(v);
            if (n > 0 && n <= 10) next.gop_sec = n;
        }
        if (form_get(body, "main_kbps", v, sizeof(v)) == 0 && v[0]) {
            int n = atoi(v);
            if (n >= 64 && n <= 8000) next.main_kbps = n;
        }
        if (form_get(body, "sub_kbps", v, sizeof(v)) == 0 && v[0]) {
            int n = atoi(v);
            if (n >= 32 && n <= 2000) next.sub_kbps = n;
        }
        if (form_get(body, "rtsp_port", v, sizeof(v)) == 0 && v[0]) {
            int n = atoi(v);
            /* The port we still listen on is free again before the restart
             * that is on its way binds. */
            if (n > 0 && n <= 65535 && n != cur.rtsp_port &&
                n != rtsp_server_listen_port() && !rtsp_port_free(n)) {
                /* The capture could not start on it, again and again. */
                send_json(fd, "{\"ok\":false,\"error\":\"this RTSP port is in use\"}");
                goto done;
            }
            if (n > 0 && n <= 65535) next.rtsp_port = n;
        }
        if (form_get(body, "enable_main", v, sizeof(v)) == 0 && v[0]) {
            next.enable_main = atoi(v) ? 1 : 0;
        }
        if (form_get(body, "enable_sub", v, sizeof(v)) == 0 && v[0]) {
            next.enable_sub = atoi(v) ? 1 : 0;
        }
        if (form_get(body, "ir_enable", v, sizeof(v)) == 0 && v[0]) {
            next.ir_enable = atoi(v) ? 1 : 0;
        }
        if (form_get(body, "main_codec", v, sizeof(v)) == 0 && v[0]) {
            if (!strcmp(v, "h264"))      next.main_codec = CAP_CODEC_H264;
            else if (!strcmp(v, "h265")) next.main_codec = CAP_CODEC_HEVC;
        }
        if (form_get(body, "sub_codec", v, sizeof(v)) == 0 && v[0]) {
            if (!strcmp(v, "h264"))      next.sub_codec = CAP_CODEC_H264;
            else if (!strcmp(v, "h265")) next.sub_codec = CAP_CODEC_HEVC;
        }
        /* IR thresholds — these are runtime-applied, not part of
         * capture_cfg, but get persisted alongside it. */
        int ir_changed = 0;
        if (form_get(body, "ir_d2n_lum", v, sizeof(v)) == 0 && v[0]) {
            unsigned u = (unsigned)strtoul(v, NULL, 10);
            if (u > 0) { ir_set_threshold(1, u); ir_changed = 1; }
        }
        if (form_get(body, "ir_n2d_lum", v, sizeof(v)) == 0 && v[0]) {
            unsigned u = (unsigned)strtoul(v, NULL, 10);
            if (u > 0) { ir_set_threshold(0, u); ir_changed = 1; }
        }
        /* Motion threshold — also runtime-applied, also persisted. */
        if (form_get(body, "md_threshold", v, sizeof(v)) == 0 && v[0]) {
            int t = atoi(v);
            if (t > 0) { motion_set_threshold(t); ir_changed = 1; }
            /* Reusing ir_changed here is sloppy naming but the
             * effect we need (don't trigger a capture restart for
             * threshold-only edits) is identical. Rename later. */
        }
        /* Speaker volume in dB. Also runtime-applied. Range
         * checking is done by the setter; we accept any int and
         * let the setter clamp. atoi("") returns 0 which is a
         * legitimate value, so we explicitly check the field
         * is present and non-empty. */
        if (form_get(body, "audio_volume_db", v, sizeof(v)) == 0 && v[0]) {
            audio_out_set_volume_db(atoi(v));
            ir_changed = 1;
        }
        if (form_get(body, "audio_in_enable", v, sizeof(v)) == 0 && v[0]) {
            audio_in_set_enable(atoi(v));
            ir_changed = 1;
        }
        if (form_get(body, "audio_aec_enable", v, sizeof(v)) == 0 && v[0]) {
            audio_in_set_aec_enable(atoi(v));
            ir_changed = 1;
        }

        /* enable_main && enable_sub both 0 would leave nothing to
         * capture — refuse the change. */
        if (!next.enable_main && !next.enable_sub) {
            send_text(fd, 400, "Bad Request",
                "at least one of main/sub must be enabled\n");
            goto done;
        }

        /* Decide if anything that requires a capture restart
         * actually changed. Bitrate alone does not (would once we
         * implement live ak_venc_set_attr); for now any encode-
         * affecting field triggers a restart. */
        int needs_restart =
            next.fps          != cur.fps          ||
            next.gop_sec      != cur.gop_sec      ||
            next.main_kbps    != cur.main_kbps    ||
            next.sub_kbps     != cur.sub_kbps     ||
            next.rtsp_port    != cur.rtsp_port    ||
            next.enable_main  != cur.enable_main  ||
            next.enable_sub   != cur.enable_sub   ||
            next.main_codec   != cur.main_codec   ||
            next.sub_codec    != cur.sub_codec    ||
            next.ir_enable    != cur.ir_enable;

        /* Persist and update the in-memory copy. */
        if (capture_cfg_set(&next) != 0) {
            send_text(fd, 500, "ERR", "save failed\n");
            goto done;
        }

        /* If only IR thresholds changed, we're done — they're live. A
         * restart still on its way covers this change as well. */
        if (needs_restart && capture_restart_request()) {
            /* capture_stop() blocks while joining the supervisor and
             * RTSP threads, which can easily consume 20-30 KB of
             * stack with their sub-frames.  This HTTP handler runs
             * on a connection thread with only 64 KB of stack, so
             * doing the stop/start inline causes a stack overflow
             * (seen as ERR_CONNECTION_RESET in Chrome's devtools).
             *
             * Fix: hand it to a detached thread with the default stack
             * size (uClibc default: 2 MB, more than enough). The browser
             * gets a clean 200 instead of a reset, as that thread leaves
             * the connection alone. */
            pthread_t rtid;
            pthread_attr_t rattr;
            pthread_attr_init(&rattr);
            pthread_attr_setdetachstate(&rattr, PTHREAD_CREATE_DETACHED);
            /* Default stack — do NOT call setstacksize here. */
            if (pthread_create(&rtid, &rattr,
                    capture_restart_thread, NULL) != 0) {
                /* Do NOT fall back to an inline capture_restart() here: this
                 * HTTP connection thread has only a 64 KB stack and capture
                 * teardown needs far more, which is the very stack overflow
                 * this detached thread exists to avoid. The new config is
                 * already persisted, so log and let it take effect on the next
                 * capture restart or reboot rather than crashing the daemon. */
                fprintf(stderr,
                    "[http] restart thread spawn failed (%s); config saved, "
                    "will apply on next restart/reboot\n", strerror(errno));
            }
            pthread_attr_destroy(&rattr);
        }

        char resp[96];
        snprintf(resp, sizeof(resp),
            "{\"ok\":true,\"restarted\":%d,\"ir_updated\":%d}",
            needs_restart ? 1 : 0, ir_changed);
        send_json(fd, resp);
    }
    else {
        send_text(fd, 404, "Not Found", "nope\n");
    }

done:
    shutdown(fd, SHUT_RDWR);
    close(fd);
}

/* Cap on concurrent connection threads. Each thread uses a 64 KiB stack, so an
 * unbounded "one detached thread per connection" accept loop lets a burst of
 * connections (or a few stuck long-lived MJPEG streams) exhaust memory/threads.
 * Above the cap we answer 503 and close instead of spawning. */
#define HTTP_MAX_CONN 32
static int             g_conn_count = 0;
static pthread_mutex_t g_conn_lock  = PTHREAD_MUTEX_INITIALIZER;

static void http_send_503(int fd)
{
    const char resp[] =
        "HTTP/1.1 503 Service Unavailable\r\n"
        "Content-Length: 20\r\n"
        "Content-Type: text/plain\r\n"
        "Connection: close\r\n"
        "\r\n"
        "Server busy, retry.\n";
    (void)send(fd, resp, sizeof(resp) - 1, MSG_NOSIGNAL);
    shutdown(fd, SHUT_RDWR);
    close(fd);
}

static void *conn_thread(void *arg)
{
    int fd = (int)(intptr_t)arg;
    handle_conn(fd);
    pthread_mutex_lock(&g_conn_lock);
    g_conn_count--;
    pthread_mutex_unlock(&g_conn_lock);
    return NULL;
}

/* ---------------------------------------------------------------- */
/* accept loop                                                      */
/* ---------------------------------------------------------------- */
static int g_listen_fd = -1;
static pthread_t g_accept_tid;
static int       g_accept_started = 0;

static void *accept_loop(void *arg)
{
    (void)arg;
    for (;;) {
        struct sockaddr_in sa;
        socklen_t sl = sizeof(sa);
        int cfd = accept(g_listen_fd, (struct sockaddr *)&sa, &sl);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            if (g_listen_fd < 0) break;
            usleep(50 * 1000);
            continue;
        }
        /* TCP_NODELAY: avoid Nagle delays on small responses (most
         * of our responses fit in one segment, but the browser's
         * subsequent requests on the same flow benefit from
         * immediate ACKs). */
        int one = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        /* The listening socket has SO_LINGER(on, 0) to skip TIME_WAIT
         * on restart, but accepted sockets on some kernels/uClibc
         * inherit that option.  An inherited linger=0 means close()
         * sends RST immediately, truncating large responses (e.g.
         * config.html at 16 KB) before the client has ACKed all the
         * data — Chrome shows ERR_CONNECTION_RESET.
         * Reset linger on every accepted socket to get normal FIN. */
        struct linger cl = { .l_onoff = 0, .l_linger = 0 };
        setsockopt(cfd, SOL_SOCKET, SO_LINGER, &cl, sizeof(cl));

        /* Admission control: refuse past the cap instead of spawning. */
        pthread_mutex_lock(&g_conn_lock);
        int busy = (g_conn_count >= HTTP_MAX_CONN);
        if (!busy) g_conn_count++;
        pthread_mutex_unlock(&g_conn_lock);
        if (busy) {
            http_send_503(cfd);
            fprintf(stderr, "[http] at connection cap (%d), 503\n", HTTP_MAX_CONN);
            continue;
        }

        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        /* Smaller stack: each thread does a single short request,
         * 64 KiB is plenty. uClibc default is often 2 MiB which
         * makes us run out of address space when the user spam-
         * clicks the nav and 20+ threads are in flight. */
        pthread_attr_setstacksize(&attr, 64 * 1024);
        int rc = pthread_create(&tid, &attr, conn_thread,
                                (void *)(intptr_t)cfd);
        pthread_attr_destroy(&attr);
        if (rc != 0) {
            /* Thread creation failed (typically EAGAIN under load): undo the
             * count, 503 and move on; the next request will likely succeed
             * once previous threads have drained. */
            pthread_mutex_lock(&g_conn_lock);
            g_conn_count--;
            pthread_mutex_unlock(&g_conn_lock);
            http_send_503(cfd);
            fprintf(stderr, "[http] thread spawn failed (%s), 503\n",
                    strerror(rc));
        }
    }
    return NULL;
}

int http_server_start(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    /* SO_LINGER (onoff=1, linger=0) makes close() send RST instead
     * of FIN, skipping TIME_WAIT entirely. Without this, restarting
     * ipcd within ~60 s of a client connection sometimes hits
     * EADDRINUSE on bind() — even with SO_REUSEADDR — because the
     * kernel keeps the previous endpoint alive in TIME_WAIT and
     * REUSEADDR is finicky on uClibc/older kernels.
     *
     * Trade-off: clients that were mid-request when we shutdown
     * see a connection reset rather than a clean half-close. For
     * an HTTP control-plane that's perfectly fine. */
    struct linger lg = { .l_onoff = 1, .l_linger = 0 };
    setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));

    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        fprintf(stderr,
            "[http] bind :%d failed: %s "
            "(stale TIME_WAIT? kill any other ipcd with `killall -9 ipcd`)\n",
            port, strerror(errno));
        close(fd); return -1;
    }
    if (listen(fd, 8) != 0) { close(fd); return -1; }

    g_listen_fd = fd;
    if (pthread_create(&g_accept_tid, NULL, accept_loop, NULL) != 0) {
        close(fd); g_listen_fd = -1; return -1;
    }
    g_accept_started = 1;
    fprintf(stderr, "[http] listening on :%d\n", port);
    return 0;
}

void http_server_stop(void)
{
    int fd = g_listen_fd;
    g_listen_fd = -1;
    if (fd >= 0) {
        /* shutdown() unblocks the accept() syscall on most kernels;
         * close() alone does not on some uClibc/kernel pairs. We
         * call both: shutdown to wake the thread, close to release
         * the descriptor + port. */
        shutdown(fd, SHUT_RDWR);
        close(fd);
    }
    if (g_accept_started) {
        /* Wait for the accept loop to actually return, otherwise
         * subsequent http_server_start() can race on g_listen_fd. */
        pthread_join(g_accept_tid, NULL);
        g_accept_started = 0;
    }
    fprintf(stderr, "[http] stopped\n");
}
