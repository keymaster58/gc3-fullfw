/* Self-contained host test for ts_mux: no ffmpeg, no external inputs.
 * Builds a tiny synthetic Annex-B H.264 stream + fake AAC frames, muxes them,
 * and structurally validates the resulting .ts (188-byte sync, PAT/PMT, PIDs,
 * audio present/absent). A full decode is covered by the separate ffmpeg-based
 * check documented in the repo; this keeps CI dependency-free. */
#include "ts_mux.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static const uint8_t sps[] = {0,0,0,1,0x67,0x42,0x00,0x0a};
static const uint8_t pps[] = {0,0,0,1,0x68,0xce,0x38,0x80};
static uint8_t idr[64]  = {0,0,0,1,0x65};   /* IDR slice (rest zero payload) */
static uint8_t pfr[48]  = {0,0,0,1,0x41};   /* non-IDR slice */

/* Read out.ts and collect which PIDs appear. Returns 0 on structural OK. */
static int check_ts(const char *path, int expect_audio) {
    FILE *f = fopen(path, "rb"); if (!f) { printf("FAIL open %s\n", path); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n <= 0 || n % 188 != 0) { printf("FAIL size %ld not a multiple of 188\n", n); fclose(f); return 1; }
    uint8_t pkt[188]; int bad = 0, pat = 0, pmt = 0, vid = 0, aud = 0;
    while (fread(pkt, 1, 188, f) == 188) {
        if (pkt[0] != 0x47) { bad = 1; break; }
        int pid = ((pkt[1] & 0x1f) << 8) | pkt[2];
        if (pid == 0x0000) pat = 1;
        else if (pid == 0x1000) pmt = 1;
        else if (pid == 0x0100) vid = 1;
        else if (pid == 0x0101) aud = 1;
    }
    fclose(f);
    int rc = 0;
    if (bad) { printf("FAIL non-0x47 sync byte\n"); rc = 1; }
    if (!pat) { printf("FAIL no PAT\n"); rc = 1; }
    if (!pmt) { printf("FAIL no PMT\n"); rc = 1; }
    if (!vid) { printf("FAIL no video PID\n"); rc = 1; }
    if (expect_audio && !aud) { printf("FAIL audio expected but no audio PID\n"); rc = 1; }
    if (!expect_audio && aud) { printf("FAIL audio PID present but none expected\n"); rc = 1; }
    return rc;
}

static int write_gop(ts_mux *m, int with_audio) {
    /* keyframe AU = SPS+PPS+IDR */
    uint8_t au[128]; size_t L = 0;
    memcpy(au+L, sps, sizeof sps); L += sizeof sps;
    memcpy(au+L, pps, sizeof pps); L += sizeof pps;
    memcpy(au+L, idr, sizeof idr); L += sizeof idr;
    uint64_t base = 9000;
    if (ts_mux_write_video_pts(m, au, L, 1, base) != 0) return 1;
    for (int i = 1; i < 15; i++)
        if (ts_mux_write_video_pts(m, pfr, sizeof pfr, 0, base + (uint64_t)i*6000) != 0) return 1;
    if (with_audio) {
        uint8_t aac[40]; memset(aac, 0x21, sizeof aac);   /* fake raw AAC payload */
        for (int j = 0; j < 7; j++)
            if (ts_mux_write_audio_pts(m, aac, sizeof aac, base + (uint64_t)j*11520) != 0) return 1;
    }
    return 0;
}

int main(void) {
    int rc = 0;

    ts_mux *m = ts_mux_open("/tmp/tsmux_av.ts", 15);
    if (!m) { printf("FAIL open mux\n"); return 1; }
    ts_mux_set_audio(m, 8000, 1);
    if (write_gop(m, 1)) { printf("FAIL write av\n"); rc = 1; }
    long nb = ts_mux_close(m);
    if (nb <= 0) { printf("FAIL close av (%ld)\n", nb); rc = 1; }
    if (check_ts("/tmp/tsmux_av.ts", 1) == 0) printf("ok   audio+video: PAT/PMT/video+audio PIDs, 188-aligned\n"); else rc = 1;

    ts_mux *m2 = ts_mux_open("/tmp/tsmux_v.ts", 15);
    if (!m2) { printf("FAIL open mux2\n"); return 1; }
    if (write_gop(m2, 0)) { printf("FAIL write v\n"); rc = 1; }   /* audio writes would be no-ops anyway */
    ts_mux_close(m2);
    if (check_ts("/tmp/tsmux_v.ts", 0) == 0) printf("ok   video-only: PAT/PMT/video PID, no audio PID\n"); else rc = 1;

    /* audio write without set_audio must be a silent no-op (never crash/emit) */
    ts_mux *m3 = ts_mux_open("/tmp/tsmux_x.ts", 15);
    uint8_t aac[16] = {0};
    if (ts_mux_write_audio_pts(m3, aac, sizeof aac, 9000) != 0) { printf("FAIL audio no-op returned error\n"); rc = 1; }
    else printf("ok   audio write without set_audio is a no-op\n");
    ts_mux_close(m3);

    printf("-----\nts_mux: %s\n", rc ? "FAILURES" : "all ok");
    return rc;
}
