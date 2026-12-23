/*
 * isp_ctl.c — live image controls (brightness, contrast, flip/mirror).
 *
 * Brightness and contrast ride the ISP "effect" block, the same block
 * cap_pipeline.c uses for night mono (uv_a). That block holds a luma
 * transform y' = y_a*y + y_b (gain, offset) and a chroma transform
 * uv' = uv_a*uv + uv_b. We only touch y_a/y_b; night mono only touches
 * uv_a/uv_b. Both do get-modify-set under the SAME lock
 * (g_isp_effect_lock, defined here, used there too) so they compose.
 *
 * Values are anchored to the camera's own ISP defaults, captured once:
 *   brightness slider -100..+100  ->  y_b = default_yb + slider*BR_K
 *   contrast   slider -100..+100  ->  y_a = default_ya * (1 + slider/200)
 * so slider 0 restores the factory image exactly, and the bounded,
 * clamped deltas can shift the picture but never destroy it ("safe range").
 *
 * The ISP reloads defaults on every capture (re)start, so a 1 Hz thread
 * re-asserts the target; the writes are idempotent (only when the target
 * differs from what the ISP currently holds), so the cost is one get()
 * per second at rest.
 *
 * Flip/mirror goes through a separate single-word ioctl wrapper.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>

#include "ipcd.h"

/* --- vendor SDK, recovered signatures --------------------------- */
typedef struct {
    unsigned short y_a;
    short          y_b;
    unsigned short uv_a;
    short          uv_b;
    unsigned short dark_margin_en;
} isp_effect_attr;
extern int AK_ISP_get_effect_attr(int dev_id, void *attr);
extern int AK_ISP_set_effect_attr(int dev_id, const void *attr);
/* single 32-bit payload: bit0 = mirror, bit1 = flip */
extern int Ak_ISP_Set_Flip_Mirror(int dev_id, const void *mode);

/* Shared with cap_pipeline.c's cap_set_chroma(). */
pthread_mutex_t g_isp_effect_lock = PTHREAD_MUTEX_INITIALIZER;

/* Config, -100..+100, 0 = factory. flip -1 = leave factory orientation
 * untouched (sensor.init / ISP default decide it); 0..3 = force an absolute
 * ISP flip (bit0 mirror, bit1 flip). Default -1 so we never fight the
 * per-mount orientation the camera already had. */
static int g_brightness = 0;
static int g_contrast   = 0;
static int g_flip       = -1;

/* Captured ISP defaults (once, when the block is first seen at rest). */
static int g_have_base  = 0;
static unsigned short g_base_ya = 0;
static short          g_base_yb = 0;

static int g_run = 0;
static int g_started = 0;
static pthread_t g_tid;

/* Safe bounds. y_b is a luma offset; keep it modest. y_a is a gain;
 * allow +/-50% of the factory value. */
#define BR_K        1   /* y_b units per slider step: +/-100 total */
#define YB_LO     (-120)
#define YB_HI      (120)

static int clampi(int v, int lo, int hi)
{ return v < lo ? lo : (v > hi ? hi : v); }

void isp_ctl_set_brightness(int v){ g_brightness = clampi(v, -100, 100); }
void isp_ctl_set_contrast(int v)  { g_contrast   = clampi(v, -100, 100); }
void isp_ctl_get(int *br, int *co, int *fl)
{ if (br)*br=g_brightness; if (co)*co=g_contrast; if (fl)*fl=g_flip; }

void isp_ctl_set_flip(int mode)
{
    if (mode < 0) { g_flip = -1; return; }   /* leave factory orientation */
    g_flip = clampi(mode, 0, 3);
    unsigned int m = (unsigned)g_flip;
    int rc = Ak_ISP_Set_Flip_Mirror(0, &m);
    fprintf(stderr, "[isp] flip/mirror -> %d (rc=%d)\n", g_flip, rc);
}

/* Compute and write the luma transform if it differs. Call under no lock. */
static void apply_once(void)
{
    isp_effect_attr e;
    pthread_mutex_lock(&g_isp_effect_lock);
    memset(&e, 0xff, sizeof(e));
    if (AK_ISP_get_effect_attr(0, &e) != 0 || e.y_a == 0xffff) {
        pthread_mutex_unlock(&g_isp_effect_lock);   /* ISP not up yet */
        return;
    }
    if (!g_have_base) {            /* first sight = factory defaults */
        g_base_ya = e.y_a;
        g_base_yb = e.y_b;
        g_have_base = 1;
        fprintf(stderr, "[isp] baseline y_a=%u y_b=%d\n", g_base_ya, g_base_yb);
    }
    int want_yb = clampi((int)g_base_yb + g_brightness * BR_K, YB_LO, YB_HI);
    int want_ya = (int)g_base_ya + (int)g_base_ya * g_contrast / 200; /* +/-50% */
    if (want_ya < 1) want_ya = 1;
    if (want_ya > 0xffff) want_ya = 0xffff;

    if (e.y_a != (unsigned short)want_ya || e.y_b != (short)want_yb) {
        e.y_a = (unsigned short)want_ya;
        e.y_b = (short)want_yb;
        AK_ISP_set_effect_attr(0, &e);
    }
    pthread_mutex_unlock(&g_isp_effect_lock);
}

static void *reassert_thread(void *arg)
{
    (void)arg;
    int up = 0;                 /* consecutive ~1 s cycles the pipeline is up */
    int since = 0;              /* ~1 s cycles since the last re-assert       */
    const int SETTLE = 3;       /* require ~3 s of continuous availability    */
    const int REASSERT_EVERY = 15;  /* safety re-push vs. a silent ISP reload */
    while (g_run) {
        apply_once();
        /* Mask gate: mark the pipeline ready once snapshot capture has been
         * continuously available for SETTLE cycles, then push the saved zones
         * once. A slow periodic re-assert guards against a silent ISP reload;
         * mask_apply() mutes its own log unless the zones changed, so this is
         * quiet. The VPSS mask ioctl is never issued before the gate opens. */
        if (snapshot_is_available()) {
            if (up < 1000) up++;
            if (up == SETTLE) {
                mask_set_ready(1);
                fprintf(stderr, "[mask] pipeline settled, masks armed\n");
                mask_reassert();            /* push once on arm */
                since = 0;
            } else if (up > SETTLE && ++since >= REASSERT_EVERY) {
                mask_reassert();
                since = 0;
            }
        } else if (up != 0) {
            up = 0;
            since = 0;
            mask_set_ready(0);  /* pipeline dropped (e.g. ISP reload) */
        }
        for (int i = 0; i < 10 && g_run; i++) usleep(100 * 1000);
    }
    return NULL;
}

/* Apply flip now and start the luma re-assert thread. */
void isp_ctl_init(void)
{
    if (g_started) return;
    if (g_flip >= 0) isp_ctl_set_flip(g_flip);   /* only if the user set one */
    g_run = 1;
    if (pthread_create(&g_tid, NULL, reassert_thread, NULL) != 0) {
        fprintf(stderr, "[isp] reassert thread spawn failed\n");
        g_run = 0;
        return;
    }
    g_started = 1;
    fprintf(stderr, "[isp] image controls active "
                    "(brightness=%d contrast=%d flip=%d)\n",
            g_brightness, g_contrast, g_flip);
}

/* Nudge the thread to apply immediately after a settings change. */
void isp_ctl_apply(void) { apply_once(); }
