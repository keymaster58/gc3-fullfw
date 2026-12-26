/* ts_mux.h — minimal MPEG-TS muxer for H.264 video + optional AAC audio.
 *
 * Wraps Annex-B access units into a .ts file (PAT/PMT + PES, PCR in the video
 * PID's adaptation field). One H.264 video PID (0x0100) and, when enabled, one
 * AAC-LC audio PID (0x0101, ADTS payload, stream_type 0x0F). No B-frames
 * (DTS == PTS). Plays in VLC, ffmpeg, Home Assistant and mpegts.js.
 *
 * Two timing models are supported:
 *   - ts_mux_write_au(): synthetic PTS from a frame counter (video only;
 *     kept for the host self-test and the video-only fallback path).
 *   - ts_mux_write_video_pts()/ts_mux_write_audio_pts(): the caller supplies
 *     an explicit 90 kHz PTS, so audio and video can be interleaved and stay
 *     in sync regardless of frame rate, pre-roll or drops. This is what the
 *     recorder uses. */
#ifndef TS_MUX_H
#define TS_MUX_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct ts_mux ts_mux;

/* Open <path> for writing. fps drives the synthetic PTS of ts_mux_write_au(). */
ts_mux *ts_mux_open(const char *path, int fps);

/* Enable an AAC audio track in the PMT. Must be called before the first write
 * (i.e. before the first keyframe emits the PAT/PMT). Once enabled the PMT
 * advertises the audio PID; feed audio with ts_mux_write_audio_pts(). */
void ts_mux_set_audio(ts_mux *m, int sample_rate, int channels);

/* Mux one Annex-B access unit with a synthetic (frame-counter) PTS.
 * PAT/PMT are (re)emitted before each keyframe so the file plays from any IDR.
 * Returns 0 on success, -1 on write error. */
int ts_mux_write_au(ts_mux *m, const uint8_t *annexb, size_t len, int is_key);

/* Mux one Annex-B access unit with an explicit 90 kHz PTS (== DTS).
 * PAT/PMT are (re)emitted before each keyframe. Returns 0 / -1. */
int ts_mux_write_video_pts(ts_mux *m, const uint8_t *annexb, size_t len,
                           int is_key, uint64_t pts90);

/* Mux one AAC frame (raw AAC-LC payload, with or without an ADTS header — the
 * caller is responsible for ADTS framing) on the audio PID with an explicit
 * 90 kHz PTS. No-op (returns 0) if audio was not enabled. Returns 0 / -1. */
int ts_mux_write_audio_pts(ts_mux *m, const uint8_t *adts, size_t len,
                           uint64_t pts90);

/* Flush and close. Returns the number of bytes written, or -1 on error. */
long ts_mux_close(ts_mux *m);

#endif /* TS_MUX_H */
