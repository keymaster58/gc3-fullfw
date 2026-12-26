/* ts_mux.h — minimal MPEG-TS muxer for a single H.264 elementary stream.
 *
 * Wraps Annex-B access units into a .ts file (PAT/PMT + PES, PCR in the video
 * PID's adaptation field). No audio, no B-frames (DTS == PTS). Enough for VLC,
 * ffmpeg, Home Assistant and mpegts.js to play back motion clips. */
#ifndef TS_MUX_H
#define TS_MUX_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct ts_mux ts_mux;

/* Open <path> for writing. fps drives the synthetic PTS (one AU = 1/fps s). */
ts_mux *ts_mux_open(const char *path, int fps);

/* Mux one Annex-B access unit (NALs with 00 00 01 / 00 00 00 01 start codes).
 * PAT/PMT are (re)emitted before each keyframe so the file plays from any IDR.
 * Returns 0 on success, -1 on write error. */
int ts_mux_write_au(ts_mux *m, const uint8_t *annexb, size_t len, int is_key);

/* Flush and close. Returns the number of bytes written. */
long ts_mux_close(ts_mux *m);

#endif /* TS_MUX_H */
