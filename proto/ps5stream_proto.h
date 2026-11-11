/* ps5stream_proto.h — PS5-Stream wire protocol (shared: PS5 payload <-> Mac viewer)
 *
 * Design goals, in priority order:
 *   1. Lowest latency physically possible for the setup. No stream-level ACKs,
 *      no retransmit, no reordering buffer on the hot path. Forward-only UDP.
 *   2. Graceful loss: a frame is sliced into independent packets; a lost slice
 *      costs at most one corrupt region of one frame, never a stall, because
 *      the next IDR/keyframe repairs it. The decoder is told to conceal.
 *   3. Zero negotiation handshake on the video path. The viewer announces
 *      itself once (HELLO); the PS5 just starts blasting frames at it. Config
 *      (codec, geometry, fps) rides in-band in every keyframe header, so a
 *      viewer that joins late self-syncs on the next keyframe.
 *
 * Transport: one UDP socket, PS5 -> Mac for media (port PS5STREAM_MEDIA_PORT),
 * Mac -> PS5 for the tiny control channel (HELLO + periodic feedback).
 *
 * Endianness: all multi-byte fields little-endian (both ends are x86-64 /
 * arm64 LE). No packing surprises: header is hand-laid and 4-byte aligned.
 */
#ifndef PS5STREAM_PROTO_H
#define PS5STREAM_PROTO_H

#include <stdint.h>

#define PS5STREAM_MAGIC        0x50533553u   /* "PS5S" */
#define PS5STREAM_VERSION      1

#define PS5STREAM_MEDIA_PORT   9960          /* PS5 -> Mac, video slices       */
#define PS5STREAM_CTRL_PORT    9961          /* Mac -> PS5, hello + feedback    */

/* One UDP datagram carries at most this much payload. 1400 keeps us under the
 * typical 1500 MTU with room for IP/UDP headers, so no IP fragmentation (IP
 * fragmentation would re-introduce the all-or-nothing loss we are avoiding). */
#define PS5STREAM_MTU_PAYLOAD  1400

/* Resolution/rate ceiling. 4K (3840x2160) up to 120 fps. The transport and
 * protocol were proven lossless at 4K120/150 Mbps (docs/PHASE-A-RESULTS.md);
 * 120 is enabled for setups whose display + decoder can use it. 60 Hz displays
 * run 4K60. At 4K60 HEVC (~80-150 Mbps, near-lossless) we use well under 20% of
 * a wired gigabit link, so the WIRE IS NOT THE BOTTLENECK -- the latency floor
 * is hardware encode+decode, not bandwidth. The transport is tuned (jumbo-frame
 * aware MTU, direct-link preference), bitrate is not clamped to fit the wire.
 * See docs/ARCHITECTURE.md "Bandwidth". */
#define PS5STREAM_W_MAX        3840
#define PS5STREAM_H_MAX        2160
#define PS5STREAM_FPS_MAX      120
#define PS5STREAM_FPS_DISPLAY  60   /* this user's panel; default when native */

/* Packet kinds (pkt_type). */
enum {
    PS5STREAM_PKT_VIDEO = 1,   /* a slice of an encoded video frame           */
    PS5STREAM_PKT_HELLO = 2,   /* viewer -> PS5: "I'm here, start/keep sending"*/
    PS5STREAM_PKT_FEEDBACK = 3,/* viewer -> PS5: loss stats, request IDR       */
    PS5STREAM_PKT_BYE   = 4,   /* viewer -> PS5: stop sending                 */
    PS5STREAM_PKT_PING  = 5,   /* viewer -> PS5: clock probe                  */
    PS5STREAM_PKT_PONG  = 6,   /* PS5 -> viewer: probe echo + console clock   */
    PS5STREAM_PKT_AUDIO = 7,   /* PS5 -> viewer: one encoded audio frame       */
};

/* Audio codec ids (ps5s_audio_hdr_t.codec). */
enum {
    PS5STREAM_AUDIO_AAC = 1,   /* raw AAC-LC frame, 1024 samples, no ADTS      */
};

/* Codec ids (carried in keyframe config, see video_hdr). */
enum {
    PS5STREAM_CODEC_H264 = 1,
    PS5STREAM_CODEC_HEVC = 2,  /* preferred for 4K: better at high bitrate     */
};

/* frame_flags bits. */
enum {
    PS5STREAM_FRAME_KEY     = 1u << 0, /* IDR/keyframe (self-contained)        */
    PS5STREAM_FRAME_CONFIG  = 1u << 1, /* this frame's slice 0 carries SPS/PPS/VPS */
    PS5STREAM_FRAME_HDR10   = 1u << 2, /* stream is HDR10 (PQ) not SDR         */
};

/* ---- Common 4-byte prefix on every datagram -------------------------------*/
typedef struct {
    uint32_t magic;     /* PS5STREAM_MAGIC */
    uint8_t  version;   /* PS5STREAM_VERSION */
    uint8_t  pkt_type;  /* enum above */
    uint16_t _pad;
} ps5s_prefix_t;

/* ---- PS5STREAM_PKT_VIDEO ---------------------------------------------------
 * Header is followed by `slice_bytes` of raw Annex-B / length-prefixed NAL data.
 * A frame of N packets shares frame_seq; slice_index runs 0..slice_count-1.
 * The viewer reassembles by (frame_seq); as soon as it holds all slice_count
 * slices (or the next frame starts) it hands the frame to the hardware decoder.
 */
typedef struct {
    ps5s_prefix_t prefix;

    uint32_t frame_seq;     /* monotonically increasing per encoded frame      */
    uint32_t capture_us;    /* PS5 capture timestamp, microseconds (for latency
                             * measurement + decoder PTS). Wraps ~71 min; fine. */
    uint16_t slice_index;   /* 0-based                                         */
    uint16_t slice_count;   /* total slices in this frame                      */
    uint16_t slice_bytes;   /* payload length that follows this header         */
    uint8_t  frame_flags;   /* PS5STREAM_FRAME_* bits                          */
    uint8_t  codec;         /* PS5STREAM_CODEC_* (echoed every frame)          */

    /* Geometry + timing config. Meaningful on CONFIG frames; echoed otherwise
     * so a late viewer can size its decoder from any keyframe. */
    uint16_t width;         /* e.g. 3840                                       */
    uint16_t height;        /* e.g. 2160                                       */
    uint8_t  fps;           /* up to 120 (PS5STREAM_FPS_MAX); 60 on 60Hz panels*/
    uint8_t  _pad2[3];
} ps5s_video_hdr_t;

/* ---- PS5STREAM_PKT_AUDIO -------------------------------------------------
 * One AAC frame per datagram (about 340 bytes at 128 kbit/s). capture_us is on
 * the same console clock as the video's, so the viewer can line the two up.
 * A viewer that doesn't know this type ignores it. */
typedef struct {
    ps5s_prefix_t prefix;
    uint32_t seq;           /* per stream, +1 per frame                         */
    uint32_t capture_us;    /* console clock (as ps5s_video_hdr_t.capture_us)   */
    uint16_t bytes;         /* payload length that follows this header          */
    uint8_t  codec;         /* PS5STREAM_AUDIO_*                                */
    uint8_t  channels;      /* 2                                                */
    uint32_t sample_rate;   /* 48000                                            */
} ps5s_audio_hdr_t;

/* ---- PS5STREAM_PKT_HELLO (viewer -> PS5) -----------------------------------
 * Sent once on viewer start, then as a keepalive every ~500 ms. The PS5 streams
 * to the source address of the most recent HELLO. want_width/height are a hint
 * (0 = "whatever is native"); the PS5 is free to ignore and stream native.
 */
typedef struct {
    ps5s_prefix_t prefix;
    uint16_t want_width;    /* 0 = native */
    uint16_t want_height;   /* 0 = native */
    uint8_t  want_fps;      /* 0 = native */
    uint8_t  want_codec;    /* 0 = PS5 chooses (HEVC preferred) */
    uint16_t _pad;
} ps5s_hello_t;

/* ---- PS5STREAM_PKT_FEEDBACK (viewer -> PS5) --------------------------------
 * Sent ~4x/sec. The ONLY thing it can force on the hot path is an IDR request
 * (when the viewer detected unrecoverable loss). Everything else is advisory
 * telemetry the encoder MAY use to nudge its bitrate. Never blocks sending.
 */
typedef struct {
    ps5s_prefix_t prefix;
    uint32_t last_frame_seq;    /* highest frame_seq fully received            */
    uint32_t slices_lost;       /* cumulative lost-slice count                 */
    uint16_t request_idr;       /* nonzero => please emit a keyframe now       */
    uint16_t measured_rtt_us;   /* best PING->PONG round trip, 0=unknown       */

    /* Viewer-side measurements the console mirrors on its Stats screen. A
     * sender that stops at measured_rtt_us (20 bytes) is still accepted. */
    uint32_t frames_decoded;    /* cumulative since the viewer started         */
    uint32_t frames_dropped;    /* cumulative: decoder behind or undecodable   */
    uint32_t latency_us;        /* capture -> present, recent average; 0=unknown
                                 * (no clock sync yet)                          */
    uint16_t decode_fps_x10;    /* frames decoded per second x10 (the stream's
                                 * rate; a 60 Hz display shows fewer of 120)   */
    uint16_t _pad2;
} ps5s_feedback_t;

#define PS5STREAM_FEEDBACK_V1_BYTES 20

/* ---- PS5STREAM_PKT_PING / PONG -------------------------------------------
 * Clock sync for glass-to-glass latency. The viewer sends its own clock; the
 * PS5 echoes it with the console clock that capture_us is taken from. With the
 * round trip, offset = ps5_us - (viewer_us + arrival_us) / 2; the viewer keeps
 * the offset from the fastest round trip it has seen. */
typedef struct {
    ps5s_prefix_t prefix;
    uint64_t viewer_us;         /* viewer clock at send                        */
} ps5s_ping_t;

typedef struct {
    ps5s_prefix_t prefix;
    uint64_t viewer_us;         /* echoed from the PING                        */
    uint64_t ps5_us;            /* console clock (capture_us's clock, 64-bit)  */
} ps5s_pong_t;

#endif /* PS5STREAM_PROTO_H */
