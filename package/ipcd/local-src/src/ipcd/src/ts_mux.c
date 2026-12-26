/* ts_mux.c — see include/ts_mux.h. */

#include "ts_mux.h"
#include <stdlib.h>
#include <string.h>

#define TS_PKT          188
#define PID_PAT         0x0000
#define PID_PMT         0x1000
#define PID_VIDEO       0x0100
#define STREAM_ID_VIDEO 0xE0
#define STREAMTYPE_H264 0x1B

struct ts_mux {
    FILE    *f;
    int      fps;
    uint64_t frame;          /* AU counter, drives PTS */
    uint8_t  cc_pat, cc_pmt, cc_vid;   /* 4-bit continuity counters */
    long     bytes;
    int      err;
};

/* --- small helpers ------------------------------------------------------- */

static uint32_t crc32_mpeg(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < n; i++) {
        crc ^= (uint32_t)p[i] << 24;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x80000000) ? (crc << 1) ^ 0x04C11DB7 : (crc << 1);
    }
    return crc;
}

static void put_pts(uint8_t *p, uint64_t pts /* 90 kHz */, int prefix /* 2 */)
{
    p[0] = (uint8_t)((prefix << 4) | (((pts >> 30) & 0x7) << 1) | 1);
    p[1] = (uint8_t)((pts >> 22) & 0xFF);
    p[2] = (uint8_t)((((pts >> 15) & 0x7F) << 1) | 1);
    p[3] = (uint8_t)((pts >> 7) & 0xFF);
    p[4] = (uint8_t)(((pts & 0x7F) << 1) | 1);
}

static int wr(ts_mux *m, const uint8_t *buf, size_t n)
{
    if (m->err) return -1;
    if (fwrite(buf, 1, n, m->f) != n) { m->err = 1; return -1; }
    m->bytes += (long)n;
    return 0;
}

/* Emit a single-packet PSI section (PAT or PMT) on its PID. */
static int wr_psi(ts_mux *m, uint16_t pid, uint8_t *cc,
                  const uint8_t *section, size_t sec_len)
{
    uint8_t pkt[TS_PKT];
    memset(pkt, 0xFF, sizeof(pkt));
    pkt[0] = 0x47;
    pkt[1] = 0x40 | ((pid >> 8) & 0x1F);   /* PUSI=1 */
    pkt[2] = pid & 0xFF;
    pkt[3] = 0x10 | (*cc & 0x0F);          /* payload only */
    *cc = (*cc + 1) & 0x0F;
    pkt[4] = 0x00;                          /* pointer_field */
    memcpy(pkt + 5, section, sec_len);      /* section fits in one packet */
    return wr(m, pkt, TS_PKT);
}

static int wr_pat(ts_mux *m)
{
    uint8_t s[16], *p = s;
    *p++ = 0x00;                 /* table_id PAT */
    *p++ = 0xB0; *p++ = 0x0D;    /* section_syntax=1, length=13 */
    *p++ = 0x00; *p++ = 0x01;    /* transport_stream_id */
    *p++ = 0xC1;                 /* version 0, current_next=1 */
    *p++ = 0x00; *p++ = 0x00;    /* section_number, last */
    *p++ = 0x00; *p++ = 0x01;    /* program_number 1 */
    *p++ = 0xE0 | ((PID_PMT >> 8) & 0x1F);
    *p++ = PID_PMT & 0xFF;
    uint32_t crc = crc32_mpeg(s, (size_t)(p - s));
    *p++ = crc >> 24; *p++ = crc >> 16; *p++ = crc >> 8; *p++ = crc;
    return wr_psi(m, PID_PAT, &m->cc_pat, s, (size_t)(p - s));
}

static int wr_pmt(ts_mux *m)
{
    uint8_t s[32], *p = s;
    *p++ = 0x02;                 /* table_id PMT */
    *p++ = 0xB0; *p++ = 0x12;    /* length = 18 */
    *p++ = 0x00; *p++ = 0x01;    /* program_number 1 */
    *p++ = 0xC1;                 /* version 0, current_next */
    *p++ = 0x00; *p++ = 0x00;
    *p++ = 0xE0 | ((PID_VIDEO >> 8) & 0x1F);   /* PCR_PID = video */
    *p++ = PID_VIDEO & 0xFF;
    *p++ = 0xF0; *p++ = 0x00;    /* program_info_length = 0 */
    *p++ = STREAMTYPE_H264;
    *p++ = 0xE0 | ((PID_VIDEO >> 8) & 0x1F);
    *p++ = PID_VIDEO & 0xFF;
    *p++ = 0xF0; *p++ = 0x00;    /* ES_info_length = 0 */
    uint32_t crc = crc32_mpeg(s, (size_t)(p - s));
    *p++ = crc >> 24; *p++ = crc >> 16; *p++ = crc >> 8; *p++ = crc;
    return wr_psi(m, PID_PMT, &m->cc_pmt, s, (size_t)(p - s));
}

/* Packetise one PES (built from up to 3 source segments) onto the video PID.
 * The first packet carries PUSI and a PCR adaptation field. */
static int wr_video_pes(ts_mux *m, const uint8_t *seg[], const size_t slen[],
                        int nseg, uint64_t pts)
{
    size_t total = 0;
    for (int i = 0; i < nseg; i++) total += slen[i];

    int    si = 0;          /* current segment */
    size_t so = 0;          /* offset in current segment */
    int    first = 1;
    size_t left = total;

    while (left > 0) {
        uint8_t pkt[TS_PKT];
        int cc = m->cc_vid & 0x0F;
        m->cc_vid = (m->cc_vid + 1) & 0x0F;

        const size_t body = TS_PKT - 4;    /* bytes after the 4-byte header */

        /* Adaptation field content: a mandatory flags byte, plus PCR on the
         * first packet. Also used (flags only) to stuff a short final packet. */
        uint8_t afc_content[7];
        size_t  afc_content_len = 0;
        int want_af = first || (!first && left < body);
        if (first) {
            afc_content[afc_content_len++] = 0x10;               /* PCR_flag */
            uint64_t base = pts;
            afc_content[afc_content_len++] = (uint8_t)(base >> 25);
            afc_content[afc_content_len++] = (uint8_t)(base >> 17);
            afc_content[afc_content_len++] = (uint8_t)(base >> 9);
            afc_content[afc_content_len++] = (uint8_t)(base >> 1);
            afc_content[afc_content_len++] = (uint8_t)(((base & 1) << 7) | 0x7E);
            afc_content[afc_content_len++] = 0x00;               /* PCR ext */
        } else if (want_af) {
            afc_content[afc_content_len++] = 0x00;               /* no flags */
        }

        /* 4-byte TS header, fixed indices (pos starts after it). */
        pkt[0] = 0x47;
        pkt[1] = (uint8_t)((first ? 0x40 : 0x00) | ((PID_VIDEO >> 8) & 0x1F));
        pkt[2] = PID_VIDEO & 0xFF;
        int pos = 4;

        size_t data_room;
        if (want_af) {
            pkt[3] = (uint8_t)((3 << 4) | cc);       /* adaptation + payload */
            size_t afield  = 1 + afc_content_len;    /* length byte + content */
            size_t room    = body - afield;
            size_t stuffing = 0;
            if (left < room) { stuffing = room - left; room = left; }
            pkt[pos++] = (uint8_t)(afc_content_len + stuffing);  /* AF length */
            for (size_t k = 0; k < afc_content_len; k++) pkt[pos++] = afc_content[k];
            for (size_t k = 0; k < stuffing; k++)        pkt[pos++] = 0xFF;
            data_room = room;
        } else {
            pkt[3] = (uint8_t)((1 << 4) | cc);       /* payload only */
            data_room = body;
        }

        size_t got = 0;
        while (got < data_room && si < nseg) {
            size_t chunk = slen[si] - so;
            if (chunk > data_room - got) chunk = data_room - got;
            memcpy(pkt + pos, seg[si] + so, chunk);
            pos += (int)chunk; so += chunk; got += chunk; left -= chunk;
            if (so >= slen[si]) { si++; so = 0; }
        }
        while (pos < TS_PKT) pkt[pos++] = 0xFF;      /* safety, should be full */
        first = 0;
        if (wr(m, pkt, TS_PKT) != 0) return -1;
    }
    return 0;
}

/* --- public -------------------------------------------------------------- */

ts_mux *ts_mux_open(const char *path, int fps)
{
    ts_mux *m = calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->f = fopen(path, "wb");
    if (!m->f) { free(m); return NULL; }
    m->fps = (fps > 0 && fps <= 60) ? fps : 15;
    return m;
}

int ts_mux_write_au(ts_mux *m, const uint8_t *annexb, size_t len, int is_key)
{
    if (!m || m->err || !annexb || len == 0) return -1;

    uint64_t pts = 90000ULL * m->frame / (uint64_t)m->fps + 90000ULL / 10; /* +0.1s lead */
    m->frame++;

    if (is_key) { if (wr_pat(m) || wr_pmt(m)) return -1; }

    /* PES header (video, PTS only, unbounded length) */
    uint8_t pes[14];
    pes[0] = 0x00; pes[1] = 0x00; pes[2] = 0x01; pes[3] = STREAM_ID_VIDEO;
    pes[4] = 0x00; pes[5] = 0x00;        /* PES_packet_length = 0 (unbounded) */
    pes[6] = 0x80;                        /* '10', no scrambling */
    pes[7] = 0x80;                        /* PTS_DTS_flags = '10' */
    pes[8] = 0x05;                        /* PES_header_data_length */
    put_pts(pes + 9, pts, 0x2);

    /* Access Unit Delimiter for player compatibility, then the AU. */
    static const uint8_t aud[6] = { 0x00, 0x00, 0x00, 0x01, 0x09, 0xF0 };
    const uint8_t *seg[3] = { pes, aud, annexb };
    const size_t  slen[3] = { sizeof(pes), sizeof(aud), len };
    return wr_video_pes(m, seg, slen, 3, pts);
}

long ts_mux_close(ts_mux *m)
{
    if (!m) return -1;
    long n = m->bytes;
    if (m->f) fclose(m->f);
    int err = m->err;
    free(m);
    return err ? -1 : n;
}
