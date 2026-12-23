/*
 * mask.c — privacy zones (up to 4 rectangles blanked out of the image).
 *
 * The vendor call ak_vpss_mask_set_area(dev, zones) takes a fixed array of
 * 4 entries, each { u16 lx, ly, rx, ry; u8 enable; u8 pad } (10-byte stride),
 * in MAIN-stream pixels (1920x1080); it scales the rectangles for the sub
 * stream itself. Recovered from libplat_vpss.so.
 *
 * We store zones resolution-independently as per-mille (0..1000) so the web
 * UI and ipcd.conf never depend on the exact sensor size, and convert to main
 * pixels only when handing them to the SDK. The fill colour is left at the
 * ISP default (black). A 1 Hz re-assert (shared with isp_ctl) survives the
 * ISP reload on a capture restart.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#include "ipcd.h"

#define MASK_N      4
#define MAIN_W      1920
#define MAIN_H      1080

/* Field order is lx, rx, ly, ry (both X first, then both Y): the SDK's own
 * bounds check compares fields 0,1 against the channel WIDTH and fields 2,3
 * against the HEIGHT, confirmed by disassembly. Getting this wrong makes the
 * SDK see an inverted rectangle and reject the call with rc=257. */
typedef struct {
    unsigned short lx, rx, ly, ry;
    unsigned char  enable, pad;
} vpss_mask_zone;                      /* 10 bytes, matches the SDK stride */
extern int ak_vpss_mask_set_area(int dev_id, const void *zones);

/* Colour: { u8 type(0..3); u8 c1,c2,c3,c4 } — components are RGB-ish; all 0 is
 * black. The mask isn't drawn until a colour has been set, so we set black. */
typedef struct { unsigned char type, c1, c2, c3, c4, pad[3]; } vpss_mask_color;
extern int ak_vpss_mask_set_color(int dev_id, const void *color);
static int g_color_set = 0;
static char g_last_sig[160] = "";   /* last zone set logged, to mute the periodic re-assert */

/* Pipeline-ready gate. The VPSS mask ioctl must never be issued before the
 * capture pipeline is fully up: a too-early call hangs the vendor driver in
 * kernel context and takes the whole camera off the network. The ISP
 * re-assert thread flips this to 1 only after the pipeline has been
 * continuously available for a few seconds, and back to 0 if it drops. */
static int g_ready = 0;
static pthread_mutex_t g_ready_lock = PTHREAD_MUTEX_INITIALIZER;

void mask_set_ready(int ready)
{
    pthread_mutex_lock(&g_ready_lock);
    g_ready = ready ? 1 : 0;
    pthread_mutex_unlock(&g_ready_lock);
}

int mask_is_ready(void)
{
    pthread_mutex_lock(&g_ready_lock);
    int r = g_ready;
    pthread_mutex_unlock(&g_ready_lock);
    return r;
}

/* Stored per-mille; enable 0/1. */
static int g_pm[MASK_N][4];            /* lx,ly,rx,ry in 0..1000 */
static int g_on[MASK_N];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static int clampi(int v, int lo, int hi)
{ return v < lo ? lo : (v > hi ? hi : v); }

/* How many zones are currently active. */
int mask_active_count(void)
{
    int n = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MASK_N; i++) if (g_on[i]) n++;
    pthread_mutex_unlock(&g_lock);
    return n;
}

/* Push the current zones to the SDK (main + sub, scaled by the SDK). */
void mask_apply(void)
{
    vpss_mask_zone z[MASK_N];
    memset(z, 0, sizeof(z));
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MASK_N; i++) {
        if (!g_on[i]) continue;
        int lx = g_pm[i][0] * MAIN_W / 1000, ly = g_pm[i][1] * MAIN_H / 1000;
        int rx = g_pm[i][2] * MAIN_W / 1000, ry = g_pm[i][3] * MAIN_H / 1000;
        if (rx <= lx || ry <= ly) continue;
        z[i].lx = (unsigned short)clampi(lx, 0, MAIN_W);
        z[i].ly = (unsigned short)clampi(ly, 0, MAIN_H);
        z[i].rx = (unsigned short)clampi(rx, 0, MAIN_W);
        z[i].ry = (unsigned short)clampi(ry, 0, MAIN_H);
        z[i].enable = 1;
    }
    int any = 0;
    for (int i = 0; i < MASK_N; i++) if (z[i].enable) any = 1;
    pthread_mutex_unlock(&g_lock);

    /* Hard gate: never issue the VPSS calls before the pipeline is ready.
     * Zones are already stored, so the re-assert thread pushes them the
     * moment the pipeline settles — nothing is lost, and an early web save
     * can never hang the driver. */
    if (!mask_is_ready()) {
        fprintf(stderr, "[mask] apply deferred: pipeline not ready (active=%d)\n", any);
        return;
    }

    /* Set a black fill once; without a colour the region stays invisible. */
    int crc = 0;
    if (any && !g_color_set) {
        vpss_mask_color black = { 0, 0, 0, 0, 0, {0,0,0} };
        crc = ak_vpss_mask_set_color(0, &black);
        g_color_set = 1;
    }
    int arc = ak_vpss_mask_set_area(0, z);

    /* Signature of what we just pushed. The periodic re-assert re-issues the
     * same zones every ~15 s to survive a silent ISP reload; logging it each
     * time would flood the log, so we only print when the zone set actually
     * changed (a web save) or the SDK rejected the call. */
    char sig[160]; size_t sn = 0; sig[0] = 0;
    for (int i = 0; i < MASK_N; i++)
        if (z[i].enable)
            sn += (size_t)snprintf(sig + sn, sizeof(sig) - sn, "%d:%u,%u,%u,%u;",
                                   i, z[i].lx, z[i].ly, z[i].rx, z[i].ry);
    if (arc != 0 || strcmp(sig, g_last_sig) != 0) {
        fprintf(stderr, "[mask] apply: active=%d color_rc=%d area_rc=%d", any, crc, arc);
        for (int i = 0; i < MASK_N; i++)
            if (z[i].enable)
                fprintf(stderr, "  z%d=[%u,%u,%u,%u]", i, z[i].lx, z[i].ly, z[i].rx, z[i].ry);
        fprintf(stderr, "\n");
        snprintf(g_last_sig, sizeof(g_last_sig), "%s", sig);
    }
}

/* Restart recovery: only re-push when there is something to show, and only
 * the caller guarantees capture is up. Never touches the SDK with no zones,
 * so a camera without privacy zones never calls the vendor function at all. */
void mask_reassert(void)
{
    if (mask_active_count() == 0) return;
    mask_apply();
}

/* Replace all zones from a "lx,ly,rx,ry;..." per-mille list (<=4 rects). */
void mask_set_from_list(const char *csv)
{
    pthread_mutex_lock(&g_lock);
    memset(g_pm, 0, sizeof(g_pm));
    memset(g_on, 0, sizeof(g_on));
    int i = 0;
    const char *p = csv ? csv : "";
    while (*p && i < MASK_N) {
        int a, b, c, d, n = 0;
        if (sscanf(p, "%d,%d,%d,%d%n", &a, &b, &c, &d, &n) == 4) {
            g_pm[i][0] = clampi(a, 0, 1000); g_pm[i][1] = clampi(b, 0, 1000);
            g_pm[i][2] = clampi(c, 0, 1000); g_pm[i][3] = clampi(d, 0, 1000);
            g_on[i] = (g_pm[i][2] > g_pm[i][0] && g_pm[i][3] > g_pm[i][1]);
            i++;
            p += n;
        }
        while (*p && *p != ';') p++;
        if (*p == ';') p++;
    }
    pthread_mutex_unlock(&g_lock);
    /* Push immediately on an explicit web save. mask_apply() is itself gated
     * on mask_is_ready(), so if the pipeline is not up yet the zones are only
     * stored and the re-assert thread applies them a few seconds later. */
    mask_apply();
}

/* JSON array for the web editor: [[lx,ly,rx,ry],...] in per-mille. */
size_t mask_to_json(char *out, size_t cap)
{
    size_t n = 0;
    pthread_mutex_lock(&g_lock);
    n += (size_t)snprintf(out + n, cap - n, "[");
    int first = 1;
    for (int i = 0; i < MASK_N; i++) {
        if (!g_on[i]) continue;
        n += (size_t)snprintf(out + n, cap - n, "%s[%d,%d,%d,%d]",
                              first ? "" : ",",
                              g_pm[i][0], g_pm[i][1], g_pm[i][2], g_pm[i][3]);
        first = 0;
    }
    n += (size_t)snprintf(out + n, cap - n, "]");
    pthread_mutex_unlock(&g_lock);
    return n;
}

/* Compact "lx,ly,rx,ry;..." for persistence in ipcd.conf (mask key). */
size_t mask_to_csv(char *out, size_t cap)
{
    size_t n = 0; out[0] = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MASK_N; i++) {
        if (!g_on[i]) continue;
        n += (size_t)snprintf(out + n, cap - n, "%s%d,%d,%d,%d",
                              n ? ";" : "",
                              g_pm[i][0], g_pm[i][1], g_pm[i][2], g_pm[i][3]);
    }
    pthread_mutex_unlock(&g_lock);
    return n;
}

/* Load from ipcd.conf value (no apply — capture may not be up yet). */
void mask_set_config(const char *csv)
{
    pthread_mutex_lock(&g_lock);
    memset(g_pm, 0, sizeof(g_pm));
    memset(g_on, 0, sizeof(g_on));
    int i = 0;
    const char *p = csv ? csv : "";
    while (*p && i < MASK_N) {
        int a, b, c, d, nn = 0;
        if (sscanf(p, "%d,%d,%d,%d%n", &a, &b, &c, &d, &nn) == 4) {
            g_pm[i][0]=clampi(a,0,1000); g_pm[i][1]=clampi(b,0,1000);
            g_pm[i][2]=clampi(c,0,1000); g_pm[i][3]=clampi(d,0,1000);
            g_on[i] = (g_pm[i][2] > g_pm[i][0] && g_pm[i][3] > g_pm[i][1]);
            i++; p += nn;
        }
        while (*p && *p != ';') p++;
        if (*p == ';') p++;
    }
    pthread_mutex_unlock(&g_lock);
}
