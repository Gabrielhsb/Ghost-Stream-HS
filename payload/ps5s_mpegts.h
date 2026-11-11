/* ps5s_mpegts.h — minimal MPEG-TS muxer for the OBS HTTP source.
 *
 * Wraps H.264 (or HEVC) Annex-B access units into an MPEG-TS stream OBS can play
 * as a Media Source (URL http://<ps5>:9963/stream.ts). TS is the most compatible
 * container for OBS's ffmpeg Media Source over HTTP: no handshake, starts on any
 * keyframe, tolerates a late join.
 *
 * It writes 188-byte TS packets: a PAT + PMT before every keyframe, then the AU
 * as a single PES split across TS packets. PCR rides the video PID. Audio, when
 * the stream has it, is AAC in ADTS frames on its own PID. No allocation.
 */
#ifndef PS5S_MPEGTS_H
#define PS5S_MPEGTS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PS5S_TS_PKT       188
#define PS5S_TS_PMT_PID   0x1000
#define PS5S_TS_VID_PID   0x0100
#define PS5S_TS_AUD_PID   0x0101
#define PS5S_TS_PCR_HZ    90000     /* MPEG-TS 90 kHz clock */

typedef struct {
  uint8_t cc_pat, cc_pmt, cc_vid, cc_aud;  /* per-PID continuity counters */
  int sent_psi;                     /* PAT/PMT emitted at least once this period */
  uint8_t stream_type;              /* 0x1b = H.264, 0x24 = HEVC */
  int has_audio;                    /* PMT lists the AAC PID */
  uint8_t version;                  /* PMT version: a new stream (codec, audio) bumps it */
} ps5s_ts_t;

/* Callback: write `len` bytes (a multiple of 188) to the OBS client. Return 0 ok. */
typedef int (*ps5s_ts_write_fn)(void *ctx, const void *buf, size_t len);

/* A client that stays connected across streams sees the PMT version change and
 * picks up the new codec; the continuity counters carry on. */
static inline void ps5s_ts_init(ps5s_ts_t *t, int is_hevc, int has_audio) {
  uint8_t version = (uint8_t)((t->version + 1) & 0x1f);
  uint8_t cc_pat = t->cc_pat, cc_pmt = t->cc_pmt, cc_vid = t->cc_vid, cc_aud = t->cc_aud;
  memset(t, 0, sizeof *t);
  t->stream_type = is_hevc ? 0x24 : 0x1b;
  t->has_audio = has_audio;
  t->version = version;
  t->cc_pat = cc_pat; t->cc_pmt = cc_pmt; t->cc_vid = cc_vid; t->cc_aud = cc_aud;
}

/* CRC-32/MPEG-2 for PSI tables. */
static inline uint32_t ps5s_ts_crc32(const uint8_t *p, int n) {
  uint32_t crc = 0xffffffff;
  for (int i = 0; i < n; i++) {
    crc ^= (uint32_t)p[i] << 24;
    for (int b = 0; b < 8; b++) crc = (crc & 0x80000000) ? (crc << 1) ^ 0x04c11db7 : crc << 1;
  }
  return crc;
}

static inline void ps5s_ts_pat(ps5s_ts_t *t, uint8_t pkt[PS5S_TS_PKT]) {
  memset(pkt, 0xff, PS5S_TS_PKT);
  pkt[0] = 0x47; pkt[1] = 0x40; pkt[2] = 0x00;         /* PID 0, PUSI */
  pkt[3] = 0x10 | (t->cc_pat++ & 0x0f);
  pkt[4] = 0x00;                                       /* pointer field */
  uint8_t *s = pkt + 5;
  s[0] = 0x00;                                         /* table_id PAT */
  s[1] = 0xb0; s[2] = 0x0d;                            /* section length 13 */
  s[3] = 0x00; s[4] = 0x01;                            /* ts id */
  s[5] = 0xc1; s[6] = 0x00; s[7] = 0x00;               /* version, section */
  s[8] = 0x00; s[9] = 0x01;                            /* program 1 */
  s[10] = 0xe0 | (PS5S_TS_PMT_PID >> 8); s[11] = PS5S_TS_PMT_PID & 0xff;
  uint32_t crc = ps5s_ts_crc32(s, 12);
  s[12] = crc >> 24; s[13] = crc >> 16; s[14] = crc >> 8; s[15] = crc;
}

static inline void ps5s_ts_pmt(ps5s_ts_t *t, uint8_t pkt[PS5S_TS_PKT]) {
  memset(pkt, 0xff, PS5S_TS_PKT);
  pkt[0] = 0x47; pkt[1] = 0x40 | (PS5S_TS_PMT_PID >> 8); pkt[2] = PS5S_TS_PMT_PID & 0xff;
  pkt[3] = 0x10 | (t->cc_pmt++ & 0x0f);
  pkt[4] = 0x00;
  uint8_t *s = pkt + 5;
  int len = t->has_audio ? 23 : 18;                    /* section length */
  s[0] = 0x02;                                         /* table_id PMT */
  s[1] = 0xb0; s[2] = (uint8_t)len;
  s[3] = 0x00; s[4] = 0x01;                            /* program 1 */
  s[5] = (uint8_t)(0xc1 | (t->version << 1)); s[6] = 0x00; s[7] = 0x00;
  s[8] = 0xe0 | (PS5S_TS_VID_PID >> 8); s[9] = PS5S_TS_VID_PID & 0xff; /* PCR PID = video */
  s[10] = 0xf0; s[11] = 0x00;                          /* program info length 0 */
  s[12] = t->stream_type;                              /* ES stream type */
  s[13] = 0xe0 | (PS5S_TS_VID_PID >> 8); s[14] = PS5S_TS_VID_PID & 0xff;
  s[15] = 0xf0; s[16] = 0x00;                          /* ES info length 0 */
  int at = 17;
  if (t->has_audio) {
    s[at++] = 0x0f;                                    /* AAC in ADTS */
    s[at++] = 0xe0 | (PS5S_TS_AUD_PID >> 8); s[at++] = PS5S_TS_AUD_PID & 0xff;
    s[at++] = 0xf0; s[at++] = 0x00;
  }
  uint32_t crc = ps5s_ts_crc32(s, at);
  s[at] = crc >> 24; s[at + 1] = crc >> 16; s[at + 2] = crc >> 8; s[at + 3] = crc;
}

static inline void ps5s_ts_put_pts(uint8_t *p, uint64_t pts90) {
  p[0] = 0x21 | ((pts90 >> 29) & 0x0e);
  p[1] = (pts90 >> 22) & 0xff;
  p[2] = 0x01 | ((pts90 >> 14) & 0xfe);
  p[3] = (pts90 >> 7) & 0xff;
  p[4] = 0x01 | ((pts90 << 1) & 0xfe);
}

/* Emit one access unit as a PES over TS packets. pts90 = PTS in 90 kHz units.
 * On a keyframe (is_key), a PAT+PMT is prepended so a late OBS join self-syncs.
 * Every AU's first packet carries the PCR; the last packet is padded with
 * adaptation-field stuffing so no filler bytes ever land in the PES payload. */
static inline int ps5s_ts_write_au(ps5s_ts_t *t, const uint8_t *au, size_t au_len,
                                   int is_key, uint64_t pts90, ps5s_ts_write_fn write, void *ctx) {
  uint8_t pkt[PS5S_TS_PKT];
  if (is_key || !t->sent_psi) {
    ps5s_ts_pat(t, pkt); if (write(ctx, pkt, PS5S_TS_PKT)) return -1;
    ps5s_ts_pmt(t, pkt); if (write(ctx, pkt, PS5S_TS_PKT)) return -1;
    t->sent_psi = 1;
  }
  pts90 &= (1ull << 33) - 1;

  /* PES header: start code, stream_id 0xE0 (video), PTS only (no B-frames). */
  uint8_t pes[14];
  pes[0] = 0x00; pes[1] = 0x00; pes[2] = 0x01; pes[3] = 0xe0;
  pes[4] = 0x00; pes[5] = 0x00;                        /* PES length 0 = unbounded (video) */
  pes[6] = 0x80; pes[7] = 0x80; pes[8] = 0x05;         /* '10', PTS flag, header len 5 */
  ps5s_ts_put_pts(pes + 9, pts90);

  const size_t total = sizeof pes + au_len;
  size_t done = 0;
  for (int first = 1; done < total; first = 0) {
    size_t left = total - done;
    int af = first ? 8 : 0;                            /* af length byte + flags + 6-byte PCR */
    if (left < (size_t)(184 - af)) af = 184 - (int)left;  /* grow the af to stuff a short tail */

    pkt[0] = 0x47;
    pkt[1] = (first ? 0x40 : 0x00) | (PS5S_TS_VID_PID >> 8);
    pkt[2] = PS5S_TS_VID_PID & 0xff;
    pkt[3] = (af ? 0x30 : 0x10) | (t->cc_vid++ & 0x0f);
    if (af) {
      pkt[4] = (uint8_t)(af - 1);                      /* length excludes itself */
      int i = 5;
      if (af >= 2) {
        pkt[i++] = (uint8_t)(first ? 0x10 | (is_key ? 0x40 : 0) : 0x00);  /* PCR, random access */
        if (first) {
          uint64_t pcr = pts90;
          pkt[i++] = pcr >> 25; pkt[i++] = pcr >> 17; pkt[i++] = pcr >> 9; pkt[i++] = pcr >> 1;
          pkt[i++] = ((pcr & 1) << 7) | 0x7e; pkt[i++] = 0x00;
        }
      }
      memset(pkt + i, 0xff, 4 + af - i);
    }

    uint8_t *w = pkt + 4 + af;
    size_t space = PS5S_TS_PKT - 4 - af;
    while (space) {                                    /* the PES header, then the AU */
      const uint8_t *src = done < sizeof pes ? pes + done : au + (done - sizeof pes);
      size_t avail = done < sizeof pes ? sizeof pes - done : total - done;
      size_t n = avail < space ? avail : space;
      memcpy(w, src, n); w += n; space -= n; done += n;
    }
    if (write(ctx, pkt, PS5S_TS_PKT)) return -1;
  }
  return 0;
}

/* Emit one AAC frame (raw, no ADTS) as an ADTS PES on the audio PID. 48 kHz
 * stereo AAC-LC. Needs the PMT to list audio (ps5s_ts_init has_audio=1). */
static inline int ps5s_ts_write_aac(ps5s_ts_t *t, const uint8_t *aac, size_t aac_len, uint64_t pts90,
                                    ps5s_ts_write_fn write, void *ctx) {
  if (!t->sent_psi || !t->has_audio || aac_len > 4000) return 0;  /* audio waits for the first keyframe */
  pts90 &= (1ull << 33) - 1;
  uint8_t head[14 + 7];
  size_t frame = aac_len + 7, pes_len = 8 + frame;
  head[0] = 0x00; head[1] = 0x00; head[2] = 0x01; head[3] = 0xc0;
  head[4] = (uint8_t)(pes_len >> 8); head[5] = (uint8_t)pes_len;
  head[6] = 0x80; head[7] = 0x80; head[8] = 0x05;
  ps5s_ts_put_pts(head + 9, pts90);
  uint8_t *a = head + 14;                              /* ADTS: MPEG-4, LC, 48 kHz, 2 ch, no CRC */
  a[0] = 0xff; a[1] = 0xf1;
  a[2] = (uint8_t)((1 << 6) | (3 << 2) | (2 >> 2));    /* profile LC-1, sf index 3 (48k), ch hi bit */
  a[3] = (uint8_t)(((2 & 3) << 6) | ((frame >> 11) & 3));
  a[4] = (uint8_t)((frame >> 3) & 0xff);
  a[5] = (uint8_t)(((frame & 7) << 5) | 0x1f);
  a[6] = 0xfc;
  const size_t total = sizeof head + aac_len;
  size_t done = 0;
  uint8_t pkt[PS5S_TS_PKT];
  for (int first = 1; done < total; first = 0) {
    size_t left = total - done;
    int af = left < 184 ? 184 - (int)left : 0;
    pkt[0] = 0x47;
    pkt[1] = (first ? 0x40 : 0x00) | (PS5S_TS_AUD_PID >> 8);
    pkt[2] = PS5S_TS_AUD_PID & 0xff;
    pkt[3] = (af ? 0x30 : 0x10) | (t->cc_aud++ & 0x0f);
    if (af) {
      pkt[4] = (uint8_t)(af - 1);
      if (af >= 2) { pkt[5] = 0x00; memset(pkt + 6, 0xff, af - 2); }
    }
    uint8_t *w = pkt + 4 + af;
    size_t space = PS5S_TS_PKT - 4 - af;
    while (space) {
      const uint8_t *src = done < sizeof head ? head + done : aac + (done - sizeof head);
      size_t avail = done < sizeof head ? sizeof head - done : total - done;
      size_t n = avail < space ? avail : space;
      memcpy(w, src, n); w += n; space -= n; done += n;
    }
    if (write(ctx, pkt, PS5S_TS_PKT)) return -1;
  }
  return 0;
}

#endif /* PS5S_MPEGTS_H */
