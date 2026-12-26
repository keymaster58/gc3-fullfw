/* nas.h — upload finalized recordings to a network share over FTP.
 *
 * The camera's kernels can't portably mount NFS/CIFS (the GC3 stock kernel has
 * no network filesystems at all), so instead of a live mount we record to the
 * SD card and mirror finalized clips/segments to the NAS with a userspace FTP
 * client. Works on both boards, needs no kernel support, and the SD buffers
 * recordings whenever the NAS is unreachable. */
#ifndef NAS_H
#define NAS_H

void nas_init(void);                 /* start the uploader thread (once) */

/* config (persisted via cfgfile) */
void nas_set_enable(int on);
void nas_set_host(const char *h);
void nas_set_port(int p);
void nas_set_user(const char *u);
void nas_set_pass(const char *p);
void nas_set_dir(const char *d);     /* remote directory to store into */
void nas_set_motion(int on);         /* upload motion clips */
void nas_set_cont(int on);           /* upload continuous segments */

/* Thread-safe snapshot of the whole NAS config + status. Callers read a
 * private copy under the lock instead of dereferencing mutable globals, so a
 * concurrent WebUI change can never tear a value the FTP thread (or the JSON
 * builder) is reading. pass is included for config persistence only; never
 * emit it — use has_pass. */
typedef struct {
    int           enable, port, motion, cont, connected;
    int           has_pass;
    unsigned long uploaded;
    char          host[64], user[64], pass[64], dir[128], status[96];
} nas_info_t;

void nas_get_info(nas_info_t *out);

#endif /* NAS_H */
