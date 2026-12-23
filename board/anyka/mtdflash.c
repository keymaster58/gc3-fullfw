/*
 * mtdflash — safe MTD writer for Anyka AK39xx cameras (no mtd-utils on the box).
 *
 *   mtdflash <source-file> <mtd-char-device> [wdt]
 *
 * Erase -> write -> READ-BACK VERIFY on the MTD char device (e.g. /dev/mtd7),
 * only the blocks the file occupies, retrying the whole cycle a few times.
 * Exit 0 ONLY when the partition reads back byte-for-byte identical to the
 * source, so the caller can refuse to reboot on a bad write.
 *
 * Third argument "wdt": feed /dev/watchdog throughout. The Anyka hardware
 * watchdog (10 s, cannot be disarmed) is normally fed by ipcd; a manual flash
 * runs with ipcd killed, and erasing megabytes of SPI NOR takes far longer
 * than 10 s, so pass "wdt" there. The boot-time SD updater runs before ipcd,
 * when the watchdog is NOT armed, and must NOT pass "wdt" (opening it would
 * needlessly arm it between partitions).
 *
 * Blinks every status LED under /sys/class/leds (except the IR LED/cut) so the
 * operator can see the flash is still running and must not cut power. LED names
 * are auto-detected, so this works whatever the board calls them.
 *
 * Static libc only, so it runs after /usr is unmounted or inside a chroot.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <mtd/mtd-user.h>
#include <linux/watchdog.h>

#define LEDS_DIR   "/sys/class/leds"
#define WDT_DEVICE "/dev/watchdog"
#define MAX_LEDS   8

static int   g_wd = -1;
static int   g_feed_wdt = 0;
static char  g_led[MAX_LEDS][160];
static int   g_nled = 0;

/* ---- watchdog ---- */
static void wd_open(void)
{
    if (!g_feed_wdt) return;
    g_wd = open(WDT_DEVICE, O_WRONLY);
    if (g_wd < 0)
        fprintf(stderr, "mtdflash: no %s (%s) — continuing\n", WDT_DEVICE, strerror(errno));
    else
        fprintf(stderr, "mtdflash: watchdog opened, feeding during flash\n");
}
static void wd_feed(void)
{
    if (g_wd < 0) return;
    if (ioctl(g_wd, WDIOC_KEEPALIVE, 0) < 0) { char c = 0; (void)!write(g_wd, &c, 1); }
}

/* ---- LEDs (auto-detected) ---- */
static void led_write(const char *base, const char *leaf, const char *val)
{
    char p[200]; snprintf(p, sizeof(p), "%s/%s", base, leaf);
    int f = open(p, O_WRONLY);
    if (f >= 0) { (void)!write(f, val, strlen(val)); close(f); }
}
static void led_scan(void)
{
    DIR *d = opendir(LEDS_DIR);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && g_nled < MAX_LEDS) {
        if (e->d_name[0] == '.') continue;
        if (strstr(e->d_name, "ir"))   continue;   /* skip irled / ircut */
        snprintf(g_led[g_nled], sizeof(g_led[0]), "%s/%s", LEDS_DIR, e->d_name);
        led_write(g_led[g_nled], "trigger", "none");
        g_nled++;
    }
    closedir(d);
    fprintf(stderr, "mtdflash: %d status LED(s) for progress blink\n", g_nled);
}
static void led_all(int on)
{
    for (int i = 0; i < g_nled; i++) led_write(g_led[i], "brightness", on ? "1" : "0");
}

/* feed watchdog + advance blink; call often (<1 s apart) */
static void tick(void)
{
    static int n = 0, on = 0;
    wd_feed();
    if ((n++ & 7) == 0) { on ^= 1; led_all(on); }
}

static int do_cycle(const char *buf, size_t len, const char *dev, const mtd_info_t *mi)
{
    unsigned es = mi->erasesize;
    unsigned erase_len = (unsigned)((len + es - 1) / es) * es;
    if (erase_len > mi->size) {
        fprintf(stderr, "mtdflash: file (%u) bigger than partition (%u)\n", erase_len, mi->size);
        return -1;
    }
    int fd = open(dev, O_RDWR | O_SYNC);
    if (fd < 0) { fprintf(stderr, "mtdflash: open %s: %s\n", dev, strerror(errno)); return -1; }

    fprintf(stderr, "mtdflash: erasing %u bytes (%u blocks of %u)...\n", erase_len, erase_len/es, es);
    for (unsigned off = 0; off < erase_len; off += es) {
        erase_info_t ei; memset(&ei, 0, sizeof(ei));
        ei.start = off; ei.length = es;
        if (ioctl(fd, MEMERASE, &ei) < 0) {
            fprintf(stderr, "mtdflash: MEMERASE @0x%x: %s\n", off, strerror(errno));
            close(fd); return -1;
        }
        tick();
    }

    fprintf(stderr, "mtdflash: writing %zu bytes...\n", len);
    if (lseek(fd, 0, SEEK_SET) != 0) { close(fd); return -1; }
    size_t done = 0;
    while (done < len) {
        size_t chunk = len - done; if (chunk > 65536) chunk = 65536;
        size_t w = 0;
        while (w < chunk) {
            ssize_t n = write(fd, buf + done + w, chunk - w);
            if (n <= 0) { fprintf(stderr, "mtdflash: write @%zu: %s\n", done+w, strerror(errno)); close(fd); return -1; }
            w += (size_t)n;
        }
        done += chunk; tick();
    }
    fsync(fd);
    close(fd);

    /* reopen before verify so the read-back comes from flash, not a buffer */
    fd = open(dev, O_RDONLY);
    if (fd < 0) { fprintf(stderr, "mtdflash: reopen %s: %s\n", dev, strerror(errno)); return -1; }
    fprintf(stderr, "mtdflash: verifying...\n");
    static char rb[65536];
    size_t pos = 0;
    while (pos < len) {
        size_t want = len - pos; if (want > sizeof(rb)) want = sizeof(rb);
        size_t got = 0;
        while (got < want) {
            ssize_t r = read(fd, rb + got, want - got);
            if (r <= 0) { fprintf(stderr, "mtdflash: read @%zu: %s\n", pos+got, strerror(errno)); close(fd); return -1; }
            got += (size_t)r;
        }
        if (memcmp(rb, buf + pos, want) != 0) {
            for (size_t i = 0; i < want; i++)
                if (rb[i] != buf[pos+i]) {
                    fprintf(stderr, "mtdflash: MISMATCH at byte %zu (0x%02x != 0x%02x)\n",
                            pos+i, (unsigned char)rb[i], (unsigned char)buf[pos+i]);
                    break;
                }
            close(fd); return -1;
        }
        pos += want; tick();
    }
    close(fd);
    fprintf(stderr, "mtdflash: VERIFY OK (%zu bytes)\n", len);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s <file> <mtddev> [wdt]\n", argv[0]); return 2; }
    const char *src = argv[1], *dev = argv[2];
    if (argc >= 4 && !strcmp(argv[3], "wdt")) g_feed_wdt = 1;

    led_scan();
    wd_open();
    led_all(1); wd_feed();

    int sf = open(src, O_RDONLY);
    if (sf < 0) { fprintf(stderr, "mtdflash: open %s: %s\n", src, strerror(errno)); return 2; }
    struct stat st;
    if (fstat(sf, &st) < 0) { close(sf); return 2; }
    size_t len = (size_t)st.st_size;
    char *buf = malloc(len);
    if (!buf) { fprintf(stderr, "mtdflash: OOM (%zu)\n", len); close(sf); return 2; }
    size_t rd = 0;
    while (rd < len) {
        ssize_t r = read(sf, buf + rd, len - rd);
        if (r <= 0) { fprintf(stderr, "mtdflash: read src: %s\n", strerror(errno)); free(buf); close(sf); return 2; }
        rd += (size_t)r; wd_feed();
    }
    close(sf);

    int mf = open(dev, O_RDONLY);
    if (mf < 0) { fprintf(stderr, "mtdflash: open %s: %s\n", dev, strerror(errno)); free(buf); return 2; }
    mtd_info_t mi;
    if (ioctl(mf, MEMGETINFO, &mi) < 0) { fprintf(stderr, "mtdflash: MEMGETINFO: %s\n", strerror(errno)); close(mf); free(buf); return 2; }
    close(mf);
    fprintf(stderr, "mtdflash: %s size=%u erasesize=%u; source=%zu bytes\n", dev, mi.size, mi.erasesize, len);

    int ok = -1;
    for (int attempt = 1; attempt <= 3; attempt++) {
        fprintf(stderr, "mtdflash: attempt %d/3\n", attempt);
        if (do_cycle(buf, len, dev, &mi) == 0) { ok = 0; break; }
        fprintf(stderr, "mtdflash: attempt %d failed\n", attempt);
        wd_feed(); sync();
    }
    free(buf);

    if (ok == 0) { led_all(1); fprintf(stderr, "mtdflash: SUCCESS\n"); return 0; }
    /* failure: fast triple-blink then leave on */
    for (int i = 0; i < 6; i++) { led_all(i & 1); usleep(150000); }
    led_all(1);
    fprintf(stderr, "mtdflash: GIVING UP after 3 attempts — do NOT reboot, not verified\n");
    return 1;
}
