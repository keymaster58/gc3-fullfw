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

int          nas_get_enable(void);
const char  *nas_get_host(void);
int          nas_get_port(void);
const char  *nas_get_user(void);
const char  *nas_get_pass(void);
const char  *nas_get_dir(void);
int          nas_get_motion(void);
int          nas_get_cont(void);

int          nas_connected(void);    /* last upload cycle reached the server */
const char  *nas_status(void);       /* short human status for the UI */
unsigned long nas_uploaded(void);    /* count of files uploaded this run */

#endif /* NAS_H */
