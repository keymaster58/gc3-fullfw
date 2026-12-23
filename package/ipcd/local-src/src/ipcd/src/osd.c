/*
 * osd.c — on-screen date/time stamp, drawn via the vendor libapp_osd_ex.so.
 *
 * Reverse-engineered API (libapp_osd_ex.so, AK3918):
 *   int ak_osd_ex_init(void);
 *   int ak_osd_ex_set_font_file(int size, const char *path);   // size>0, path must exist
 *   int ak_osd_ex_set_font_size(int slot, int size);           // slot 0..3
 *   int ak_osd_ex_set_color(int fg, int bg);                   // palette idx 0..15
 *   int ak_osd_ex_set_rect(int chn, int region, int x, int y, int w, int h);
 *   int ak_osd_ex_draw_str(int chn, int region, int x, int y, const char *s, int len);
 *   int ak_osd_ex_clean_str(int chn, int region);
 *
 * The font file is a vendor asset: it is NOT shipped, it is taken from the
 * camera's own flash at install time and placed at OSD_FONT. We only reference
 * it by path here, never embed it.
 *
 * Opt-in: disabled unless osd_enable=1 in ipcd.conf, and the draw calls are
 * gated on the capture pipeline being up (same rule as the privacy mask) so a
 * too-early vendor call can never hang the VI.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>

#include "ipcd.h"
#include "osd_font.h"

/* Low-level init (libmpi_osd). The vendor ak_osd_init takes a 5-field
 * osd_attr; ak_osd_ex_init() calls it with an all-zero struct (its globals are
 * never set), so region_num=0 and create_canvas later fails with
 * ERROR_OSD_CREATE_CANVAS_FAILED = (MODULE_ID_OSD<<24)|1 = 0x11000001. We call
 * it ourselves with a proper osd_attr (struct + enum values from the AK3918
 * SDK's ak_osd.h). */
enum ak_color_mode { AK_OSD_COLOR_FMT_YUV = 0, AK_OSD_COLOR_FMT_RGB = 1 };
enum ak_color_type { AK_OSD_TYPE_COLOR = 0, AK_OSD_TYPE_MONO = 1 };
struct osd_attr {
    int           color_mode_index;   /* YUV or RGB                     */
    unsigned int *color_table;        /* 16-entry palette               */
    unsigned int  region_num;         /* regions per channel, [1,4] def 3 */
    int           color_type;         /* color or mono                  */
    unsigned int  bit_width;          /* 1, 2 or 4 (default 4)          */
};
extern int ak_osd_init(const struct osd_attr *attr);

/* Low-level canvas API (libmpi_osd), used directly — our libapp_osd_ex.so is a
 * different version whose set_rect wrapper rejects create_canvas. Struct layout
 * and field order from the AK3918 SDK's ak_osd.h. */
struct ak_vector { int x; int y; };
struct osd_canvas_info {
    int channel_id;
    int region_id;
    struct ak_vector pos_in_yuv;
    int region_size_height;   /* NB: height before width */
    int region_size_width;
    int canvas_color_index;
    int alpha;
};
struct osd_drawing_info {
    int channel_id;
    int region_id;
    const unsigned char *buffer;   /* 4-bit-per-pixel dot data */
    int buffer_size;
    int bitmap_size_height;
    int bitmap_size_width;
    struct ak_vector pos_in_region;
};
extern int ak_osd_create_canvas(const struct osd_canvas_info *info);
extern int ak_osd_draw_bitmap_to_canvas(const struct osd_drawing_info *info);
extern int ak_osd_set_to_vi(void);
extern int ak_osd_set_canvas_enable(int channel_id, int region_id, int enable);

/* 16-colour RGB palette (0x00RRGGBB). Index 0 black, 1 white. */
static unsigned int g_palette[16] = {
    /* ARGB8888 — matches the AK3918 SDK sample's rgb_color_tables.
     * Index 0 fully transparent, index 1 opaque white, index 2 opaque black. */
    0x00000000, 0xffffffff, 0xff000000, 0xff0000ff,
    0xff00ff00, 0xffff0000, 0xffffff00, 0xffff00ff,
    0xff00ffff, 0xff786085, 0xff2c8aa0, 0xff68d535,
    0xff34aa5a, 0xff43e9ab, 0xff4b55a5, 0xff008080,
};
static const struct osd_attr g_init_cfg = {
    AK_OSD_COLOR_FMT_RGB,   /* palette is RGB, converted to YUV internally */
    g_palette,
    1,                      /* region_num = 1 (we use region 0 only) */
    AK_OSD_TYPE_COLOR,
    4,                      /* bit_width = 4 */
};

extern int ak_osd_ex_init(void);
extern int ak_osd_ex_set_font_file(int size, const char *path);
extern int ak_osd_ex_set_font_size(int slot, int size);
extern int ak_osd_ex_set_color(int fg, int bg);
extern int ak_osd_ex_set_rect(int chn, int region, int x, int y, int w, int h);
extern int ak_osd_ex_draw_str(int chn, int region, int x, int y, const char *s, int len);
extern int ak_osd_ex_clean_str(int chn, int region);

#define OSD_CHN      0          /* main stream */
#define OSD_REGION   0
#define OSD_FONT_DEF "/usr/share/ak_font_16.bin"

static int  g_enable   = 0;
static int  g_x        = 16;
static int  g_y        = 16;
static int  g_size     = 16;
static int  g_fg       = 1;     /* palette index guesses; tunable from config */
static int  g_bg       = 0;
static char g_format[48] = "%Y-%m-%d %H:%M:%S";
static char g_font[96]   = OSD_FONT_DEF;
static int  g_time_en   = 1;        /* show date/time line (default on)   */
static int  g_name_en   = 0;        /* show camera-name line (default off)*/
static char g_name[40]  = "";       /* the camera name text               */
static int  g_name_top  = 1;        /* 1 = name above time, 0 = below     */
static int  g_outline   = 1;        /* draw contrasting 1px text outline  */
static char g_tz[48]    = "CET-1CEST,M3.5.0,M10.5.0";  /* POSIX TZ (Berlin)*/
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static int  g_ax = 16, g_ay = 16;   /* 16-aligned draw position */
static int  g_cw = 512, g_chh = 32; /* canvas width/height */
static int  g_scale  = 2;           /* glyph pixel scale (from size)      */
static int  g_lines  = 1;           /* number of text lines in the canvas */
static unsigned char *g_buf = NULL; /* 4bpp render buffer (g_cw*g_chh/2)  */
static int  g_started  = 0;
static int  g_ready    = 0;     /* pipeline settled + OSD initialised */
static pthread_t g_tid;
static int  g_run      = 0;

/* ---- config setters (from cfgfile / web) ---- */
void osd_cfg_enable(int v)       { g_enable = v ? 1 : 0; }
void osd_cfg_x(int v)            { if (v >= 0 && v < 4000) g_x = v; }
void osd_cfg_y(int v)            { if (v >= 0 && v < 4000) g_y = v; }
void osd_cfg_size(int v)         { if (v > 0 && v <= 64)   g_size = v; }
void osd_cfg_fg(int v)           { if (v >= 0 && v <= 15)  g_fg = v; }
void osd_cfg_bg(int v)           { if (v >= 0 && v <= 15)  g_bg = v; }
void osd_cfg_format(const char *v){ pthread_mutex_lock(&g_lock); snprintf(g_format, sizeof(g_format), "%s", v?v:""); pthread_mutex_unlock(&g_lock); }
void osd_cfg_font(const char *v) { pthread_mutex_lock(&g_lock); snprintf(g_font, sizeof(g_font), "%s", (v&&v[0])?v:OSD_FONT_DEF); pthread_mutex_unlock(&g_lock); }
int  osd_cfg_get_enable(void)    { return g_enable; }
int  osd_cfg_get_x(void)         { return g_x; }
int  osd_cfg_get_y(void)         { return g_y; }
int  osd_cfg_get_size(void)      { return g_size; }
int  osd_cfg_get_fg(void)        { return g_fg; }
int  osd_cfg_get_bg(void)        { return g_bg; }
const char *osd_cfg_get_format(void){ return g_format; }
const char *osd_cfg_get_font(void){ return g_font; }
void osd_cfg_time_enable(int v)  { g_time_en = v ? 1 : 0; }
void osd_cfg_name_enable(int v)  { g_name_en = v ? 1 : 0; }
void osd_cfg_name(const char *v) { pthread_mutex_lock(&g_lock); snprintf(g_name, sizeof(g_name), "%s", v?v:""); pthread_mutex_unlock(&g_lock); }
void osd_cfg_name_top(int v)     { g_name_top = v ? 1 : 0; }
void osd_cfg_outline(int v)      { g_outline = v ? 1 : 0; }
void osd_apply_tz(void)          { pthread_mutex_lock(&g_lock); setenv("TZ", g_tz, 1); pthread_mutex_unlock(&g_lock); tzset(); }
void osd_cfg_tz(const char *v)   { pthread_mutex_lock(&g_lock); if (v&&v[0]) snprintf(g_tz, sizeof(g_tz), "%s", v); pthread_mutex_unlock(&g_lock); osd_apply_tz(); }
int  osd_cfg_get_time_enable(void){ return g_time_en; }
int  osd_cfg_get_name_enable(void){ return g_name_en; }
const char *osd_cfg_get_name(void){ return g_name; }
int  osd_cfg_get_name_top(void)  { return g_name_top; }
int  osd_cfg_get_outline(void)   { return g_outline; }
const char *osd_cfg_get_tz(void) { return g_tz; }

/* Initialise the OSD subsystem once, when the pipeline is ready. Returns 0 ok. */
/* Create the OSD canvas. MUST be called from the capture pipeline right after
 * ak_vi_enable_dev and BEFORE the encoders bind to the VI channel — the vendor
 * create_canvas modifies the VI channel region config and the SDK sample does
 * it in exactly that window. Called once; sets g_ready on success. */
static void osd_draw_one(void);

/* Blit one ASCII glyph into the 4bpp top-down buffer at pixel (px,py),
 * scaled by g_scale, using palette index `fg` for set pixels. The buffer is
 * g_cw wide; even x -> low nibble, odd x -> high nibble (SDK packing). */
static void blit_char(unsigned char *buf, int px, int py, unsigned char ch, int fg)
{
    if (ch < OSD_FONT_FIRST || ch > OSD_FONT_LAST) ch = '?';
    const unsigned short *gl = osd_font[ch - OSD_FONT_FIRST];
    int s = g_scale;
    for (int gy = 0; gy < OSD_FONT_H; gy++) {
        unsigned short row = gl[gy];
        for (int gx = 0; gx < OSD_FONT_W; gx++) {
            if (!((row >> (OSD_FONT_W - 1 - gx)) & 1)) continue;
            for (int sy = 0; sy < s; sy++) {
                int y = py + gy * s + sy;
                if (y < 0 || y >= g_chh) continue;
                unsigned char *line = buf + y * (g_cw / 2);
                for (int sx = 0; sx < s; sx++) {
                    int x = px + gx * s + sx;
                    if (x < 0 || x >= g_cw) continue;
                    if (x & 1) line[x/2] = (line[x/2] & 0x0f) | ((fg & 0xf) << 4);
                    else       line[x/2] = (line[x/2] & 0xf0) | (fg & 0xf);
                }
            }
        }
    }
}

/* Render the enabled lines (name and/or time) into g_buf and push to VI. */
static void osd_render(void)
{
    if (!g_ready || !g_buf) return;
    char name[40], fmt[48]; int fg, time_en, name_en, name_top, outline;
    pthread_mutex_lock(&g_lock);
    snprintf(name, sizeof(name), "%s", g_name);
    snprintf(fmt, sizeof(fmt), "%s", g_format);
    fg = g_fg; time_en = g_time_en; name_en = g_name_en && name[0]; name_top = g_name_top;
    outline = g_outline;
    pthread_mutex_unlock(&g_lock);
    /* contrasting outline colour: black halo for light text, white for dark */
    int oc = (fg == 2) ? 1 : 2;

    char tbuf[48] = "";
    if (time_en) {
        time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
        strftime(tbuf, sizeof(tbuf), fmt[0] ? fmt : "%Y-%m-%d %H:%M:%S", &tm);
    }

    /* Order the lines: name on top or bottom. */
    const char *lines[2]; int nl = 0;
    if (name_en && name_top) lines[nl++] = name;
    if (time_en)             lines[nl++] = tbuf;
    if (name_en && !name_top) lines[nl++] = name;
    if (nl == 0) { memset(g_buf, 0, g_cw * g_chh / 2); osd_draw_one(); return; }

    memset(g_buf, 0, g_cw * g_chh / 2);     /* clear to transparent (index 0) */
    int gh = OSD_FONT_H * g_scale;
    for (int i = 0; i < nl; i++) {
        int py = i * gh;
        for (int c = 0; lines[i][c]; c++) {
            int px = c * OSD_FONT_W * g_scale;
            if (px + OSD_FONT_W * g_scale > g_cw) break;   /* clip overflow */
            unsigned char ch = (unsigned char)lines[i][c];
            if (outline) {
                /* 1px halo: blit the glyph in the contrast colour at the 8
                 * surrounding offsets, then the fill on top. Readable on any
                 * background. */
                static const int ox[8] = {-1,0,1,-1,1,-1,0,1};
                static const int oy[8] = {-1,-1,-1,0,0,1,1,1};
                for (int k = 0; k < 8; k++)
                    blit_char(g_buf, px + ox[k], py + oy[k], ch, oc);
            }
            blit_char(g_buf, px, py, ch, fg);
        }
    }
    osd_draw_one();
}

/* Push the current g_buf to the canvas region and commit to VI. */
static void osd_draw_one(void)
{
    struct osd_drawing_info draw = {0};
    draw.channel_id = OSD_CHN;
    draw.region_id  = OSD_REGION;
    draw.buffer     = g_buf;
    draw.buffer_size = g_cw * g_chh / 2;
    draw.bitmap_size_height = g_chh;
    draw.bitmap_size_width  = g_cw;
    draw.pos_in_region.x = 0;
    draw.pos_in_region.y = 0;
    int rc = ak_osd_draw_bitmap_to_canvas(&draw);
    int rv = ak_osd_set_to_vi();
    static int once = 0;
    if (!once) { fprintf(stderr, "[osd] draw rc=0x%x set_to_vi rc=0x%x (%dx%d)\n",
                         rc, rv, g_cw, g_chh); once = 1; }
}

/* Create the OSD canvas. MUST be called from the capture pipeline right after
 * ak_vi_enable_dev and BEFORE the encoders bind to the VI channel. Sizes the
 * canvas for the enabled lines (name/time) and allocates the render buffer.
 * Called once; sets g_ready on success. */
int osd_prepare_canvas(void)
{
    if (!g_enable) return 0;
    int x, y, sz, bg, time_en, name_en, nl;
    char name[40];
    pthread_mutex_lock(&g_lock);
    x = g_x; y = g_y; sz = g_size; bg = g_bg;
    time_en = g_time_en; name_en = g_name_en && g_name[0];
    snprintf(name, sizeof(name), "%s", g_name);
    pthread_mutex_unlock(&g_lock);

    /* glyph scale from configured size: 16->1x, 32->2x, 48->3x (clamp 1..4) */
    int scale = sz / 16; if (scale < 1) scale = 1; if (scale > 4) scale = 4;
    g_scale = scale;

    /* Reserve both lines so the name can be toggled on/off live (the canvas
     * geometry is fixed at create time). A single line is used only if the
     * name feature is clearly unwanted — we keep 2 to allow runtime toggle. */
    (void)time_en; (void)name_en;
    nl = 2;
    g_lines = nl;

    /* widest line in chars: timestamp is 19; reserve room for a name too. */
    int maxchars = 19;
    if ((int)strlen(name) > maxchars) maxchars = (int)strlen(name);
    if (maxchars < 20) maxchars = 20;          /* floor for a later-typed name */

    int cw  = maxchars * OSD_FONT_W * scale;
    cw = (cw + 15) & ~15;                       /* 16-align width (even req.)  */
    int vcap = 1920 - (x & ~15) - 16; if (cw > vcap) cw = vcap & ~15;
    int chh = nl * OSD_FONT_H * scale;
    chh = (chh + 15) & ~15;                      /* 16-align height            */

    int irc = ak_osd_init(&g_init_cfg);
    fprintf(stderr, "[osd] ak_osd_init rc=%d (0x%x)\n", irc, irc);

    int ax = x & ~15, ay = y & ~15;
    struct osd_canvas_info canvas = {0};
    canvas.channel_id = OSD_CHN;
    canvas.region_id = OSD_REGION;
    canvas.pos_in_yuv.x = ax;
    canvas.pos_in_yuv.y = ay;
    canvas.region_size_height = chh;
    canvas.region_size_width = cw;
    canvas.canvas_color_index = bg;
    canvas.alpha = 0;          /* region 0 like the SDK sample (opaque overlay) */
    int rrc = ak_osd_create_canvas(&canvas);
    fprintf(stderr, "[osd] create_canvas(ch=%d rg=%d %d,%d %dx%d scale=%d lines=%d) rc=0x%x\n",
            OSD_CHN, OSD_REGION, ax, ay, cw, chh, scale, nl, rrc);
    g_ax = ax; g_ay = ay; g_cw = cw; g_chh = chh;
    if (rrc != 0) {
        fprintf(stderr, "[osd] canvas not available — OSD disabled\n");
        return -1;
    }
    free(g_buf);
    g_buf = calloc(1, cw * chh / 2);
    if (!g_buf) { fprintf(stderr, "[osd] buffer alloc failed\n"); return -1; }
    ak_osd_set_canvas_enable(OSD_CHN, OSD_REGION, 1);
    g_ready = 1;
    fprintf(stderr, "[osd] canvas ready\n");
    return 0;
}

static void *osd_thread(void *arg)
{
    (void)arg;
    /* Wait until the capture pipeline has created the canvas, then redraw the
     * timestamp (and optional name) once a second. */
    while (g_run) {
        if (g_ready) osd_render();
        for (int i = 0; i < 10 && g_run; i++) usleep(100*1000);
    }
    return NULL;
}

void osd_init(void)
{
    if (g_started) return;
    osd_apply_tz();             /* local time for the clock (and snapshots) */
    g_run = 1;
    if (pthread_create(&g_tid, NULL, osd_thread, NULL) != 0) { g_run = 0; return; }
    g_started = 1;
    fprintf(stderr, "[osd] thread started (enable=%d)\n", g_enable);
}
