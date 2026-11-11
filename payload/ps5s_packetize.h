/* ps5s_packetize.h — slice an encoded frame into PS5-Stream UDP datagrams.
 *
 * This is the latency-critical piece and it is identical on PS5 and on the Mac
 * host harness, so it lives on its own with no platform dependencies: give it
 * an encoded access unit (Annex-B NAL bytes) and a "send one datagram" callback,
 * and it emits the PS5STREAM_PKT_VIDEO slices for one frame.
 *
 * It never allocates and never blocks: it walks the AU in MTU-sized chunks and
 * calls `send` for each. The caller owns the socket and the timing.
 */
#ifndef PS5S_PACKETIZE_H
#define PS5S_PACKETIZE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../proto/ps5stream_proto.h"

/* Callback: send one fully-formed datagram (header+payload already contiguous
 * in `buf`, `len` bytes). Return 0 on success. `ctx` is caller state. */
typedef int (*ps5s_send_fn)(void *ctx, const void *buf, size_t len);

typedef struct {
    uint32_t frame_seq;   /* caller increments per frame */
    uint16_t width, height;
    uint8_t  fps;
    uint8_t  codec;       /* PS5STREAM_CODEC_* */
} ps5s_stream_cfg_t;

/* Emit one frame as VIDEO slices. `au`/`au_len` = encoded access unit.
 * `is_key` marks IDR; `has_config` marks that SPS/PPS(/VPS) is prepended in au.
 * `capture_us` = capture timestamp for latency measurement.
 * Returns 0 if every slice sent, else the first nonzero send() return. */
static inline int
ps5s_send_frame(const ps5s_stream_cfg_t *cfg, const uint8_t *au, size_t au_len,
                int is_key, int has_config, int hdr10, uint32_t capture_us,
                ps5s_send_fn send, void *ctx)
{
    /* One datagram = header + up to PS5STREAM_MTU_PAYLOAD bytes of AU. */
    const size_t chunk = PS5STREAM_MTU_PAYLOAD;
    uint16_t slice_count = (uint16_t)((au_len + chunk - 1) / chunk);
    if (slice_count == 0) slice_count = 1; /* always send at least one (even empty) */

    uint8_t frame_flags = 0;
    if (is_key)     frame_flags |= PS5STREAM_FRAME_KEY;
    if (has_config) frame_flags |= PS5STREAM_FRAME_CONFIG;
    if (hdr10)      frame_flags |= PS5STREAM_FRAME_HDR10;

    /* Stack datagram buffer: header + one MTU chunk. */
    uint8_t pkt[sizeof(ps5s_video_hdr_t) + PS5STREAM_MTU_PAYLOAD];
    ps5s_video_hdr_t *h = (ps5s_video_hdr_t *)pkt;

    size_t off = 0;
    for (uint16_t i = 0; i < slice_count; i++) {
        size_t remain = au_len - off;
        uint16_t sb = (uint16_t)(remain < chunk ? remain : chunk);

        h->prefix.magic   = PS5STREAM_MAGIC;
        h->prefix.version = PS5STREAM_VERSION;
        h->prefix.pkt_type= PS5STREAM_PKT_VIDEO;
        h->prefix._pad    = 0;
        h->frame_seq   = cfg->frame_seq;
        h->capture_us  = capture_us;
        h->slice_index = i;
        h->slice_count = slice_count;
        h->slice_bytes = sb;
        h->frame_flags = frame_flags;
        h->codec       = cfg->codec;
        h->width       = cfg->width;
        h->height      = cfg->height;
        h->fps         = cfg->fps;
        h->_pad2[0] = h->_pad2[1] = h->_pad2[2] = 0;

        if (sb) memcpy(pkt + sizeof(*h), au + off, sb);

        int rc = send(ctx, pkt, sizeof(*h) + sb);
        if (rc) return rc;
        off += sb;
    }
    return 0;
}

#endif /* PS5S_PACKETIZE_H */
