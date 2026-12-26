/* recorder.h — motion-triggered .ts clip recorder.
 *
 * The main H.264 stream is fed in from the capture loop; recent access units
 * are kept in a pre-roll ring. On motion start a clip is opened (pre-roll +
 * live), and closed a configurable post-roll after motion stops. Writing runs
 * on its own thread so SD latency never stalls capture. */
#ifndef RECORDER_H
#define RECORDER_H

#include <stddef.h>
#include <stdint.h>

void recorder_init(int fps);        /* start the writer thread (once) */
void recorder_feed(const uint8_t *annexb, size_t len, int is_key);
void recorder_on_motion(int on);    /* from the motion detector */

void recorder_set_enable(int on);
void recorder_set_pre(int seconds);
void recorder_set_post(int seconds);
void recorder_set_audio(int on);    /* record an AAC audio track */
void recorder_set_cont(int on);     /* continuous (segmented) recording */
void recorder_set_cont_seg(int seconds); /* continuous segment length */
int  recorder_get_enable(void);
int  recorder_get_pre(void);
int  recorder_get_post(void);
int  recorder_get_audio(void);      /* audio track configured on? */
int  recorder_audio_active(void);   /* AAC encoder actually running? */
int  recorder_get_cont(void);       /* continuous recording configured on? */
int  recorder_get_cont_seg(void);
int  recorder_cont_active(void);    /* a continuous segment is open now? */

int  recorder_sd_present(void);          /* SD mounted + writable */
unsigned long recorder_sd_free_mb(void); /* free MB on the SD (0 if none) */
int  recorder_is_recording(void);        /* a clip is currently open */

#endif /* RECORDER_H */
