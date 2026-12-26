/* nas.c — see include/nas.h.
 *
 * A background thread scans /tmp/sd/rec for finalized .ts files and uploads
 * each one to the configured FTP server, then drops a marker under
 * /tmp/sd/rec/.up/ so it is never uploaded twice. "Finalized" = not written in
 * the last FINAL_AGE_S seconds, which keeps us from grabbing a clip or segment
 * that the recorder still has open. Local files are kept (SD rotation reclaims
 * space); the NAS ends up with a mirror of the recordings. */

#include "nas.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/select.h>

#define REC_DIR     "/tmp/sd/rec"
#define MOTION_DIR  "/tmp/sd/rec/motion"
#define CONT_DIR    "/tmp/sd/rec/cont"
#define UP_DIR      "/tmp/sd/rec/.up"
#define FINAL_AGE_S 20            /* a file idle this long is considered closed */
#define SCAN_EVERY  10            /* seconds between scans */
#define CTRL_TMO    10            /* control/data socket timeout, seconds */

/* ---- config ---- */
static pthread_mutex_t g_l = PTHREAD_MUTEX_INITIALIZER;
static int  g_enable = 0, g_port = 21, g_motion = 1, g_cont = 1;
static char g_host[64] = "", g_user[64] = "", g_pass[64] = "", g_dir[128] = "";

static volatile int  g_connected = 0;
static volatile unsigned long g_uploaded = 0;
static char g_status[96] = "idle";
static int  g_started = 0;

static void set_status(const char *s) {
    pthread_mutex_lock(&g_l); snprintf(g_status, sizeof(g_status), "%s", s); pthread_mutex_unlock(&g_l);
}

/* Copy a config string, dropping control characters (< 0x20 and DEL). This is
 * the single choke point that prevents CR/LF (and other control bytes) in a
 * host/user/pass/dir value from being injected as extra FTP commands, and also
 * keeps the value from breaking the JSON status output. Truncates to the
 * destination size. */
static void san_cfg(char *dst, size_t dstsz, const char *src) {
    size_t j = 0;
    if (!src) { if (dstsz) dst[0] = 0; return; }
    for (size_t i = 0; src[i] && j + 1 < dstsz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20 || c == 0x7f) continue;   /* drop CR, LF, TAB, etc. */
        dst[j++] = (char)c;
    }
    if (dstsz) dst[j] = 0;
}

/* ---- config accessors ---- */
void nas_set_enable(int on){ pthread_mutex_lock(&g_l); g_enable=on?1:0; pthread_mutex_unlock(&g_l); }
void nas_set_host(const char *h){ pthread_mutex_lock(&g_l); san_cfg(g_host,sizeof(g_host),h); pthread_mutex_unlock(&g_l); }
void nas_set_port(int p){ if(p<1||p>65535)p=21; pthread_mutex_lock(&g_l); g_port=p; pthread_mutex_unlock(&g_l); }
void nas_set_user(const char *u){ pthread_mutex_lock(&g_l); san_cfg(g_user,sizeof(g_user),u); pthread_mutex_unlock(&g_l); }
void nas_set_pass(const char *p){ pthread_mutex_lock(&g_l); san_cfg(g_pass,sizeof(g_pass),p); pthread_mutex_unlock(&g_l); }
void nas_set_dir(const char *d){ pthread_mutex_lock(&g_l); san_cfg(g_dir,sizeof(g_dir),d); pthread_mutex_unlock(&g_l); }
void nas_set_motion(int on){ pthread_mutex_lock(&g_l); g_motion=on?1:0; pthread_mutex_unlock(&g_l); }
void nas_set_cont(int on){ pthread_mutex_lock(&g_l); g_cont=on?1:0; pthread_mutex_unlock(&g_l); }

void nas_get_info(nas_info_t *o)
{
    if (!o) return;
    pthread_mutex_lock(&g_l);
    o->enable = g_enable; o->port = g_port; o->motion = g_motion; o->cont = g_cont;
    snprintf(o->host, sizeof(o->host), "%s", g_host);
    snprintf(o->user, sizeof(o->user), "%s", g_user);
    snprintf(o->pass, sizeof(o->pass), "%s", g_pass);
    snprintf(o->dir,  sizeof(o->dir),  "%s", g_dir);
    snprintf(o->status, sizeof(o->status), "%s", g_status);
    o->has_pass = g_pass[0] ? 1 : 0;
    pthread_mutex_unlock(&g_l);
    /* these are plain ints / updated atomically; read outside the lock */
    o->connected = g_connected;
    o->uploaded  = g_uploaded;
}

/* ---- tiny FTP client ---- */

static int set_tmo(int fd) {
    struct timeval tv = { CTRL_TMO, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return 0;
}

static int tcp_connect(const char *host, int port) {
    char portstr[8]; snprintf(portstr, sizeof(portstr), "%d", port);
    struct addrinfo hints, *res = NULL, *rp;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) return -1;
    int fd = -1;
    for (rp = res; rp; rp = rp->ai_next) {
        fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (fd < 0) continue;
        /* non-blocking connect with a bounded wait, so an unreachable host
         * (SYN dropped) can't wedge the uploader thread for ~2 minutes. */
        int fl = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int rc = connect(fd, rp->ai_addr, rp->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            fd_set wf; FD_ZERO(&wf); FD_SET(fd, &wf);
            struct timeval tv = { CTRL_TMO, 0 };
            if (select(fd + 1, NULL, &wf, NULL, &tv) == 1) {
                int err = 0; socklen_t el = sizeof(err);
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
                rc = err ? -1 : 0;
            } else rc = -1;   /* timeout or error */
        }
        fcntl(fd, F_SETFL, fl);        /* back to blocking */
        if (rc == 0) { set_tmo(fd); break; }
        close(fd); fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

/* Read one FTP reply (handles multi-line "NNN-..." continuations). Returns the
 * 3-digit code, or -1 on error. Copies the last line into line[]. */
static int ftp_reply(int fd, char *line, size_t linesz) {
    char buf[512]; int code = -1;
    for (;;) {
        /* read a line */
        size_t n = 0; char c;
        while (n < sizeof(buf) - 1) {
            ssize_t r = recv(fd, &c, 1, 0);
            if (r <= 0) return -1;
            if (c == '\n') break;
            if (c != '\r') buf[n++] = c;
        }
        buf[n] = 0;
        if (line) snprintf(line, linesz, "%s", buf);
        if (n >= 3 && buf[0]>='0'&&buf[0]<='9' && buf[1]>='0'&&buf[1]<='9' && buf[2]>='0'&&buf[2]<='9') {
            code = (buf[0]-'0')*100 + (buf[1]-'0')*10 + (buf[2]-'0');
            /* "NNN " = final line; "NNN-" = continuation */
            if (n == 3 || buf[3] == ' ') return code;
        }
    }
}

static int ftp_cmd(int fd, const char *cmd, char *line, size_t linesz) {
    char out[256]; int ln = snprintf(out, sizeof(out), "%s\r\n", cmd);
    if (send(fd, out, (size_t)ln, 0) != ln) return -1;
    return ftp_reply(fd, line, linesz);
}

/* Parse a 227 PASV reply into host/port. Returns 0 on success. */
static int parse_pasv(const char *line, char *host, size_t hostsz, int *port) {
    const char *p = strchr(line, '(');
    if (!p) return -1;
    int a,b,c,d,p1,p2;
    if (sscanf(p+1, "%d,%d,%d,%d,%d,%d", &a,&b,&c,&d,&p1,&p2) != 6) return -1;
    snprintf(host, hostsz, "%d.%d.%d.%d", a,b,c,d);
    *port = p1*256 + p2;
    return 0;
}

/* Upload one local file to <remote_dir>/<name>. Returns 0 on success. */
/* CWD into dir, creating it first if needed. Returns 0 on success. dir is one
 * path level relative to the current remote directory. */
static int ftp_ensure_cwd(int c, const char *dir) {
    char line[512], cmd[160];
    snprintf(cmd, sizeof(cmd), "CWD %s", dir);
    if (ftp_cmd(c, cmd, line, sizeof(line)) / 100 == 2) return 0;
    snprintf(cmd, sizeof(cmd), "MKD %s", dir); ftp_cmd(c, cmd, line, sizeof(line));
    snprintf(cmd, sizeof(cmd), "CWD %s", dir);
    return (ftp_cmd(c, cmd, line, sizeof(line)) / 100 == 2) ? 0 : -1;
}

static int ftp_put(const char *host, int port, const char *user, const char *pass,
                   const char *rdir, const char *sub, const char *localpath, const char *name) {
    char line[512];
    int c = tcp_connect(host, port);
    if (c < 0) { set_status("connect failed"); return -1; }
    int ok = -1, data = -1, fdf = -1;

    if (ftp_reply(c, line, sizeof(line)) / 100 != 2) { set_status("no banner"); goto done; }
    { char cmd[128]; snprintf(cmd, sizeof(cmd), "USER %s", user[0]?user:"anonymous");
      int r = ftp_cmd(c, cmd, line, sizeof(line));
      if (r == 331) { snprintf(cmd, sizeof(cmd), "PASS %s", pass);
                      r = ftp_cmd(c, cmd, line, sizeof(line)); }
      if (r / 100 != 2) { set_status("login failed"); goto done; } }
    ftp_cmd(c, "TYPE I", line, sizeof(line));
    /* change to (and create) the remote base directory, then the per-category
     * subfolder (rec/ for continuous segments, motion/ for motion clips). */
    if (rdir && rdir[0]) {
        if (ftp_ensure_cwd(c, rdir) != 0) { set_status("no remote dir"); goto done; }
    }
    if (sub && sub[0]) {
        if (ftp_ensure_cwd(c, sub) != 0) { set_status("no remote subdir"); goto done; }
    }
    /* passive data connection */
    if (ftp_cmd(c, "PASV", line, sizeof(line)) != 227) { set_status("PASV failed"); goto done; }
    { char dhost[32]; int dport;
      if (parse_pasv(line, dhost, sizeof(dhost), &dport) != 0) { set_status("PASV parse"); goto done; }
      data = tcp_connect(dhost, dport);
      if (data < 0) { set_status("data connect failed"); goto done; } }
    /* issue STOR, expect 1xx preliminary */
    { char cmd[160]; snprintf(cmd, sizeof(cmd), "STOR %s", name);
      if (ftp_cmd(c, cmd, line, sizeof(line)) / 100 != 1) { set_status("STOR rejected"); goto done; } }
    /* stream the file over the data socket */
    fdf = open(localpath, O_RDONLY);
    if (fdf < 0) { set_status("local open failed"); goto done; }
    { char b[16384]; ssize_t r; int werr = 0;
      while ((r = read(fdf, b, sizeof(b))) > 0) {
          ssize_t off = 0;
          while (off < r) { ssize_t w = send(data, b + off, (size_t)(r - off), 0);
                            if (w <= 0) { werr = 1; break; } off += w; }
          if (werr) break;
      }
      if (werr || r < 0) { set_status("data send failed"); goto done; } }
    close(data); data = -1;                 /* EOF on data = transfer complete */
    if (ftp_reply(c, line, sizeof(line)) / 100 == 2) ok = 0;       /* 226 */
    else set_status("STOR not confirmed");

done:
    if (fdf >= 0) close(fdf);
    if (data >= 0) close(data);
    if (c >= 0) { send(c, "QUIT\r\n", 6, 0); close(c); }
    return ok;
}

/* Lightweight reachability probe: connect + log in + QUIT. Returns 0 if the
 * server is reachable and the credentials work. Used to report an accurate
 * "reachable" status on scan cycles that have nothing new to upload. */
static int ftp_probe(const char *host, int port, const char *user, const char *pass) {
    char line[512];
    int c = tcp_connect(host, port);
    if (c < 0) return -1;
    int ok = -1;
    if (ftp_reply(c, line, sizeof(line)) / 100 == 2) {
        char cmd[128]; snprintf(cmd, sizeof(cmd), "USER %s", user[0]?user:"anonymous");
        int r = ftp_cmd(c, cmd, line, sizeof(line));
        if (r == 331) { snprintf(cmd, sizeof(cmd), "PASS %s", pass);
                        r = ftp_cmd(c, cmd, line, sizeof(line)); }
        if (r / 100 == 2) ok = 0;
    }
    send(c, "QUIT\r\n", 6, 0); close(c);
    return ok;
}

/* ---- scan + upload ---- */

/* A clip name is safe to put in an FTP STOR iff it is a bare basename of
 * [0-9A-Za-z._-], contains no "..", and ends in ".ts". Defense in depth: names
 * come from our own recording dirs, but validating before STOR rules out CR/LF
 * or path tricks reaching the FTP command even if a stray file appears. */
static int nas_name_ok(const char *n) {
    size_t l = n ? strlen(n) : 0;
    if (l < 4 || l > 64) return 0;
    if (strcmp(n + l - 3, ".ts") != 0) return 0;
    if (strstr(n, "..")) return 0;
    for (size_t i = 0; i < l; i++) {
        char c = n[i];
        if (!((c>='0'&&c<='9')||(c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='.'||c=='_'||c=='-'))
            return 0;
    }
    return 1;
}

/* Local path of a clip, by category prefix (cont-* under cont/, else motion/). */
static void clip_path(const char *name, char *out, size_t sz) {
    const char *sub = (strncmp(name, "cont-", 5) == 0) ? CONT_DIR : MOTION_DIR;
    snprintf(out, sz, "%s/%s", sub, name);
}

static int marker_path(char *out, size_t sz, const char *name) {
    return snprintf(out, sz, "%s/%s", UP_DIR, name);
}
static int is_uploaded(const char *name) {
    char m[200]; marker_path(m, sizeof(m), name);
    return access(m, F_OK) == 0;
}
static void mark_uploaded(const char *name) {
    char m[200]; marker_path(m, sizeof(m), name);
    int fd = open(m, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
}

/* Drop markers whose .ts no longer exists (clip rotated out), to bound the
 * marker directory. */
static void prune_markers(void) {
    DIR *d = opendir(UP_DIR); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char ts[200]; clip_path(e->d_name, ts, sizeof(ts));
        if (access(ts, F_OK) != 0) {
            char m[200]; snprintf(m, sizeof(m), "%s/%s", UP_DIR, e->d_name);
            unlink(m);
        }
    }
    closedir(d);
}

static void *nas_loop(void *arg) {
    (void)arg;
    for (;;) {
        sleep(SCAN_EVERY);
        if (!g_enable || !g_host[0]) { g_connected = 0; continue; }

        mkdir(UP_DIR, 0755);
        prune_markers();

        /* snapshot config under lock */
        pthread_mutex_lock(&g_l);
        char host[64], user[64], pass[64], dir[128];
        int port = g_port, want_motion = g_motion, want_cont = g_cont;
        snprintf(host,sizeof(host),"%s",g_host); snprintf(user,sizeof(user),"%s",g_user);
        snprintf(pass,sizeof(pass),"%s",g_pass); snprintf(dir,sizeof(dir),"%s",g_dir);
        pthread_mutex_unlock(&g_l);

        time_t now = time(NULL);
        int did = 0, fail = 0;
        const char *dirs[2] = { MOTION_DIR, CONT_DIR };
        const char *cats[2] = { "motion", "cont" };
        int wants[2];  wants[0] = want_motion; wants[1] = want_cont;
        for (int di = 0; di < 2 && !fail; di++) {
            if (!wants[di]) continue;
            DIR *d = opendir(dirs[di]);
            if (!d) continue;
            struct dirent *e;
            while ((e = readdir(d))) {
                size_t l = strlen(e->d_name);
                if (l < 4 || strcmp(e->d_name + l - 3, ".ts") != 0) continue;
                if (!nas_name_ok(e->d_name)) continue;   /* skip unsafe names */
                if (is_uploaded(e->d_name)) continue;

                char path[200]; snprintf(path, sizeof(path), "%s/%s", dirs[di], e->d_name);
                struct stat st;
                if (stat(path, &st) != 0 || st.st_size < 65536) continue;  /* skip tiny/unusable */
                if (now - st.st_mtime < FINAL_AGE_S) continue;             /* still being written */

                if (ftp_put(host, port, user, pass, dir, cats[di], path, e->d_name) == 0) {
                    mark_uploaded(e->d_name);
                    g_uploaded++; did++;
                    char s[96]; snprintf(s, sizeof(s), "uploaded %s", e->d_name); set_status(s);
                } else {
                    fail = 1;   /* stop this cycle, retry next scan */
                    break;
                }
            }
            closedir(d);
        }

        /* Report reachability independently of whether there was anything new
         * to upload: a transfer proves the server is up; an idle cycle confirms
         * it with a cheap login probe; a transfer failure means not reachable. */
        if (did > 0 && !fail) {
            g_connected = 1;
        } else if (fail) {
            g_connected = 0;
        } else {
            g_connected = (ftp_probe(host, port, user, pass) == 0) ? 1 : 0;
            if (g_connected) {
                char s[96]; snprintf(s, sizeof(s), "connected, %lu uploaded", g_uploaded);
                set_status(s);
            } else {
                set_status("not reachable");
            }
        }
    }
    return NULL;
}

void nas_init(void) {
    if (g_started) return;
    pthread_t t;
    if (pthread_create(&t, NULL, nas_loop, NULL) == 0) { pthread_detach(t); g_started = 1; }
}
