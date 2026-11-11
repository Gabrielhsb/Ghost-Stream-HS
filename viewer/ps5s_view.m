/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 theghostonline
 *
 * ps5s_view.m: the Ghost Stream macOS viewer.
 *
 * UDP in (PS5STREAM_MEDIA_PORT) -> reassemble frame -> VideoToolbox hardware
 * decode -> present via SDL2/Metal, with a glass-to-glass latency HUD. Audio
 * frames (AAC) are decoded with AudioToolbox and played through SDL with a
 * short queue, so sound stays as close to live as the picture.
 *
 * Latency-first choices:
 *   - recv loop runs on its own thread; frames handed to decode the instant the
 *     last slice of a frame arrives OR the next frame starts (whichever first),
 *     so a single lost tail slice never stalls — we decode what we have.
 *   - VTDecompressionSession in low-latency mode, async disabled => output in
 *     submit order with minimal internal queueing.
 *   - SDL presents with vsync; we also log capture_us -> present delta per frame.
 *   - Sends HELLO on start + every 500ms so the PS5 knows where to stream, and
 *     a FEEDBACK with request_idr when it sees a gap it can't conceal.
 *
 * Build: see viewer/Makefile. Objective-C + VideoToolbox + SDL2.
 */
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#import <CoreMedia/CoreMedia.h>
#import <AudioToolbox/AudioToolbox.h>
#include <SDL2/SDL.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include "../proto/ps5stream_proto.h"

/* ---- reassembly ---------------------------------------------------------- */
#define MAX_SLICES 8192
#define MAX_AU_BYTES (8 * 1024 * 1024)   /* 8 MiB: generous for a 4K keyframe   */

typedef struct {
    uint32_t frame_seq;
    uint16_t slice_count;
    uint16_t got;                 /* slices received */
    uint8_t  have[MAX_SLICES];    /* bitmap-ish: 1 if slice i present */
    uint32_t capture_us;
    uint8_t  frame_flags, codec;
    uint16_t width, height; uint8_t fps;
    size_t   len;
    uint8_t  buf[MAX_AU_BYTES];   /* assembled AU (slices are in order on wire) */
    /* slice byte offsets so an out-of-order or missing-middle slice still lands
     * at the right place; we store per-slice (offset,len) as we see them. */
    uint32_t slice_off[MAX_SLICES];
    uint16_t slice_len[MAX_SLICES];
} frame_asm_t;

typedef struct {
    int sock;
    struct sockaddr_in ps5_ctrl;      /* where to send HELLO/FEEDBACK */
    int have_ps5_addr;
    _Atomic int ps5_known;            /* ps5_ctrl came from the console itself,
                                       * not the broadcast we start with      */

    /* clock sync: console clock = our clock + clock_offset, taken from the
     * fastest PING->PONG round trip of the last ~10 s */
    _Atomic int64_t clock_offset;
    _Atomic int clock_synced;
    _Atomic uint32_t best_rtt_us;
    uint64_t best_rtt_at;

    VTDecompressionSessionRef vt;
    CMVideoFormatDescriptionRef fmt;
    int cfg_w, cfg_h, cfg_codec;
    int have_key;                     /* a keyframe decoded since the format */

    frame_asm_t cur;
    uint32_t last_completed_seq;

    /* completed-frame ring: recv thread fills, decode thread drains, so the
     * recv thread never blocks in VideoToolbox during a keyframe burst. */
    #define FRAME_RING 8
    frame_asm_t ring[FRAME_RING];
    _Atomic uint32_t ring_head;   /* next slot recv will write (producer) */
    _Atomic uint32_t ring_tail;   /* next slot decode will read (consumer) */
    pthread_mutex_t ring_lock;
    pthread_cond_t  ring_cond;

    /* stats */
    _Atomic uint32_t slices_lost;
    _Atomic uint32_t last_frame_seq;
    _Atomic uint32_t want_idr;
    _Atomic uint32_t frames_dropped_ring; /* ring full => producer overwrote */
    _Atomic double   last_latency_ms;
    _Atomic uint32_t decode_errors;       /* frames VT refused or failed       */
    _Atomic uint32_t decode_fps_x10;      /* decoded frames per second x10     */
    _Atomic uint32_t latency_avg_us;      /* capture -> present, last second   */

    /* present handoff: decoded CVImageBuffer ready to draw */
    pthread_mutex_t img_lock;
    CVImageBufferRef ready_img;
    uint32_t ready_capture_us;
    uint32_t decoded_total;
} viewer_t;

static uint64_t now_us64(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000ull + ts.tv_nsec / 1000ull;
}
static uint32_t now_us(void) { return (uint32_t)now_us64(); }

/* Microseconds from capture on the console to now on this Mac, or -1 before
 * the clocks are synced. capture_us is the low 32 bits of the console clock. */
static int64_t latency_since_capture(viewer_t *v, uint32_t capture_us) {
    if (!atomic_load(&v->clock_synced)) return -1;
    uint32_t console_now = (uint32_t)(now_us64() + atomic_load(&v->clock_offset));
    return (int32_t)(console_now - capture_us);
}

/* ---- audio: AAC -> float PCM -> SDL queue -------------------------------- */
/* The queue is kept between AUDIO_LOW_MS and AUDIO_HIGH_MS: it starts playing
 * once AUDIO_LOW_MS is buffered (absorbs network jitter) and drops frames
 * while it holds more than AUDIO_HIGH_MS (never drifts behind the picture). */
#define AUDIO_LOW_MS  50
#define AUDIO_HIGH_MS 140
#define AUDIO_BYTES_PER_MS (48 * 2 * 4)

static struct {
    AudioConverterRef conv;
    SDL_AudioDeviceID dev;            /* 0 = no device (headless): decode only */
    int playing;
    const uint8_t *in;                /* the packet the converter is fed      */
    UInt32 in_len;
    AudioStreamPacketDescription desc;
    _Atomic uint32_t frames, dropped, errors;
} g_audio;

static OSStatus audio_feed(AudioConverterRef c, UInt32 *packets, AudioBufferList *io,
                           AudioStreamPacketDescription **desc, void *user) {
    (void)c; (void)user;
    if (!g_audio.in) { *packets = 0; return 1; }  /* "no more for now" */
    io->mNumberBuffers = 1;
    io->mBuffers[0].mData = (void *)g_audio.in;
    io->mBuffers[0].mDataByteSize = g_audio.in_len;
    io->mBuffers[0].mNumberChannels = 2;
    g_audio.desc = (AudioStreamPacketDescription){0, 0, g_audio.in_len};
    if (desc) *desc = &g_audio.desc;
    *packets = 1;
    g_audio.in = NULL;
    return noErr;
}

static int audio_init(int with_device) {
    AudioStreamBasicDescription in = {0}, out = {0};
    in.mSampleRate = 48000; in.mFormatID = kAudioFormatMPEG4AAC;
    in.mFormatFlags = kMPEG4Object_AAC_LC; in.mFramesPerPacket = 1024; in.mChannelsPerFrame = 2;
    out.mSampleRate = 48000; out.mFormatID = kAudioFormatLinearPCM;
    out.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    out.mBitsPerChannel = 32; out.mChannelsPerFrame = 2; out.mFramesPerPacket = 1;
    out.mBytesPerFrame = 8; out.mBytesPerPacket = 8;
    OSStatus st = AudioConverterNew(&in, &out, &g_audio.conv);
    if (st != noErr) { fprintf(stderr, "[audio] AAC decoder: %d\n", (int)st); return -1; }
    if (with_device) {
        SDL_AudioSpec want = {0}, have;
        want.freq = 48000; want.format = AUDIO_F32SYS; want.channels = 2; want.samples = 512;
        g_audio.dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (!g_audio.dev) fprintf(stderr, "[audio] no output device: %s\n", SDL_GetError());
    }
    return 0;
}

static void on_audio_packet(const uint8_t *pkt, ssize_t n) {
    if (n < (ssize_t)sizeof(ps5s_audio_hdr_t) || !g_audio.conv) return;
    const ps5s_audio_hdr_t *h = (const ps5s_audio_hdr_t *)pkt;
    if (h->codec != PS5STREAM_AUDIO_AAC || h->bytes == 0 ||
        (ssize_t)(sizeof *h + h->bytes) > n) return;
    if (g_audio.dev && SDL_GetQueuedAudioSize(g_audio.dev) > AUDIO_HIGH_MS * AUDIO_BYTES_PER_MS) {
        atomic_fetch_add(&g_audio.dropped, 1);
        return;
    }
    static float pcm[4096 * 2];
    g_audio.in = pkt + sizeof *h;
    g_audio.in_len = h->bytes;
    UInt32 frames = 4096;
    AudioBufferList out = {1, {{2, sizeof pcm, pcm}}};
    OSStatus st = AudioConverterFillComplexBuffer(g_audio.conv, audio_feed, NULL, &frames, &out, NULL);
    g_audio.in = NULL;
    if (st != noErr && st != 1) { atomic_fetch_add(&g_audio.errors, 1); return; }
    if (!frames) return;
    atomic_fetch_add(&g_audio.frames, 1);
    if (!g_audio.dev) return;
    SDL_QueueAudio(g_audio.dev, pcm, frames * 8);
    Uint32 queued = SDL_GetQueuedAudioSize(g_audio.dev);
    if (!g_audio.playing && queued >= AUDIO_LOW_MS * AUDIO_BYTES_PER_MS) {
        SDL_PauseAudioDevice(g_audio.dev, 0);
        g_audio.playing = 1;
    } else if (g_audio.playing && queued == 0) {
        SDL_PauseAudioDevice(g_audio.dev, 1);  /* ran dry: buffer up again */
        g_audio.playing = 0;
    }
}

/* ---- VideoToolbox decode ------------------------------------------------- */
static void decode_cb(void *decompressionOutputRefCon,
                      void *sourceFrameRefCon, OSStatus status,
                      VTDecodeInfoFlags infoFlags, CVImageBufferRef imageBuffer,
                      CMTime pts, CMTime dur) {
    (void)infoFlags; (void)dur;
    viewer_t *v = (viewer_t *)decompressionOutputRefCon;
    uint32_t cap_us = (uint32_t)(uintptr_t)sourceFrameRefCon;
    if (getenv("PS5S_DEBUG")) {
        static int cc = 0;
        if (status != noErr || (cc++ % 60) == 0)
            fprintf(stderr, "[decode_cb] status=%d img=%p\n", (int)status, (void*)imageBuffer);
    }
    if (status != noErr || !imageBuffer) {
        atomic_fetch_add(&v->decode_errors, 1);
        atomic_store(&v->want_idr, 1);
        return;
    }
    v->decoded_total++;
    pthread_mutex_lock(&v->img_lock);
    if (v->ready_img) CVBufferRelease(v->ready_img);
    v->ready_img = CVBufferRetain(imageBuffer);
    v->ready_capture_us = cap_us;
    pthread_mutex_unlock(&v->img_lock);
}

/* Build (or rebuild on geometry change) the format description from the
 * parameter sets found at the head of a CONFIG keyframe. Annex-B: we scan for
 * start codes and hand VT the raw NALs as parameter sets. */
static int ensure_format(viewer_t *v, const frame_asm_t *f);
static const uint8_t *find_start(const uint8_t *p, const uint8_t *end, int *sc_len);

/* Convert an Annex-B access unit (start codes) to AVCC/HVCC (4-byte big-endian
 * length prefixes) in `out`, dropping parameter-set NALs (VT gets those from
 * the format description, not the sample data). Returns out length, 0 on error.
 * VCL and SEI NALs are kept. */
static size_t annexb_to_avcc(const uint8_t *in, size_t in_len, int is_hevc,
                             uint8_t *out, size_t out_cap) {
    const uint8_t *p = in, *end = in + in_len;
    size_t w = 0;
    int sc; const uint8_t *s = find_start(p, end, &sc);
    while (s) {
        const uint8_t *nal = s + sc;            /* sc is THIS start code's len */
        int sc2; const uint8_t *nx = find_start(nal, end, &sc2);
        const uint8_t *nal_end = nx ? nx : end;
        size_t nlen = nal_end - nal;
        if (nlen > 0) {
            int type = is_hevc ? ((nal[0] >> 1) & 0x3f) : (nal[0] & 0x1f);
            /* Keep only VCL NALs (the coded slices). HEVC VCL = 0..31,
             * H.264 VCL = 1..5. Drop VPS/SPS/PPS (VT has them from the format
             * description), AUD, SEI and everything else — VT decodes slices
             * fine without them and stray SEI/AUD can trip BadDataErr. */
            int is_vcl = is_hevc ? (type <= 31) : (type >= 1 && type <= 5);
            if (is_vcl) {
                if (w + 4 + nlen > out_cap) return 0;
                out[w++] = (uint8_t)(nlen >> 24); out[w++] = (uint8_t)(nlen >> 16);
                out[w++] = (uint8_t)(nlen >> 8);  out[w++] = (uint8_t)(nlen);
                memcpy(out + w, nal, nlen); w += nlen;
            }
        }
        s = nx; sc = sc2;   /* carry the NEXT start code's length forward */
    }
    return w;
}

static OSStatus feed_decoder(viewer_t *v, const frame_asm_t *f) {
    if (!v->vt || v->cfg_w != f->width || v->cfg_h != f->height ||
        v->cfg_codec != f->codec) {
        v->have_key = 0;
        if (ensure_format(v, f) != 0) return -1;
    }
    /* Until a keyframe has decoded, a P-frame would only paint on nothing. */
    if (!v->have_key) {
        if (!(f->frame_flags & PS5STREAM_FRAME_KEY)) return -1;
        v->have_key = 1;
    }
    /* VT wants length-prefixed (AVCC/HVCC) NALs, not Annex-B start codes.
     * Convert into a scratch buffer and drop the parameter sets (VT has them
     * from the format description). */
    if (getenv("PS5S_DEBUG")) {
        static int once2 = 0;
        if (!once2++) {
            fprintf(stderr, "[au] len=%zu first20:", f->len);
            for (int i = 0; i < 20 && (size_t)i < f->len; i++)
                fprintf(stderr, " %02x", f->buf[i]);
            fprintf(stderr, "\n");
            FILE *df = fopen("/tmp/ps5s_au0.bin", "wb");
            if (df) { fwrite(f->buf, 1, f->len, df); fclose(df); }
        }
    }
    static uint8_t avcc[MAX_AU_BYTES];
    size_t avcc_len = annexb_to_avcc(f->buf, f->len,
                                     f->codec == PS5STREAM_CODEC_HEVC,
                                     avcc, sizeof(avcc));
    if (avcc_len == 0) return -1;
    if (getenv("PS5S_DEBUG")) {
        static int once = 0;
        if (!once++) {
            fprintf(stderr, "[avcc] len=%zu first16:", avcc_len);
            for (int i = 0; i < 16 && (size_t)i < avcc_len; i++)
                fprintf(stderr, " %02x", avcc[i]);
            fprintf(stderr, "\n");
        }
    }

    CMBlockBufferRef bb = NULL;
    OSStatus s = CMBlockBufferCreateWithMemoryBlock(
        kCFAllocatorDefault, NULL, avcc_len, kCFAllocatorDefault, NULL, 0, avcc_len,
        0, &bb);
    if (s != noErr) return s;
    CMBlockBufferReplaceDataBytes(avcc, bb, 0, avcc_len);

    CMSampleBufferRef sb = NULL;
    const size_t sz = avcc_len;
    s = CMSampleBufferCreate(kCFAllocatorDefault, bb, true, NULL, NULL, v->fmt,
                             1, 0, NULL, 1, &sz, &sb);
    CFRelease(bb);
    if (s != noErr) return s;

    VTDecodeInfoFlags out = 0;
    /* No temporal/async: we want each frame out as soon as it decodes, in
     * submit order, for lowest latency. */
    s = VTDecompressionSessionDecodeFrame(
        v->vt, sb, 0, (void *)(uintptr_t)f->capture_us, &out);
    CFRelease(sb);
    return s;
}

/* ---- control channel: HELLO / FEEDBACK ----------------------------------- */
static void send_hello(viewer_t *v) {
    if (!v->have_ps5_addr) return;
    ps5s_hello_t h = {0};
    h.prefix.magic = PS5STREAM_MAGIC; h.prefix.version = PS5STREAM_VERSION;
    h.prefix.pkt_type = PS5STREAM_PKT_HELLO;
    h.want_width = 0; h.want_height = 0; h.want_fps = 0; h.want_codec = 0;
    sendto(v->sock, &h, sizeof(h), 0,
           (struct sockaddr *)&v->ps5_ctrl, sizeof(v->ps5_ctrl));
}
static void send_ping(viewer_t *v) {
    if (!v->have_ps5_addr) return;
    ps5s_ping_t p = {0};
    p.prefix.magic = PS5STREAM_MAGIC; p.prefix.version = PS5STREAM_VERSION;
    p.prefix.pkt_type = PS5STREAM_PKT_PING;
    p.viewer_us = now_us64();
    sendto(v->sock, &p, sizeof(p), 0,
           (struct sockaddr *)&v->ps5_ctrl, sizeof(v->ps5_ctrl));
}
static void send_bye(viewer_t *v) {
    if (!v->have_ps5_addr) return;
    ps5s_prefix_t p = {PS5STREAM_MAGIC, PS5STREAM_VERSION, PS5STREAM_PKT_BYE, 0};
    sendto(v->sock, &p, sizeof(p), 0,
           (struct sockaddr *)&v->ps5_ctrl, sizeof(v->ps5_ctrl));
}
/* Sent ~4x/sec: the loss counters, an IDR request when needed, and the
 * viewer-side numbers the console shows on its Stats screen. */
static void send_feedback(viewer_t *v, int req_idr) {
    if (!v->have_ps5_addr || !atomic_load(&v->ps5_known)) return;
    ps5s_feedback_t fb = {0};
    fb.prefix.magic = PS5STREAM_MAGIC; fb.prefix.version = PS5STREAM_VERSION;
    fb.prefix.pkt_type = PS5STREAM_PKT_FEEDBACK;
    fb.last_frame_seq = atomic_load(&v->last_frame_seq);
    fb.slices_lost = atomic_load(&v->slices_lost);
    fb.request_idr = req_idr ? 1 : 0;
    uint32_t rtt = atomic_load(&v->best_rtt_us);
    fb.measured_rtt_us = rtt > 65535 ? 65535 : (uint16_t)rtt;
    fb.frames_decoded = v->decoded_total;
    fb.frames_dropped = atomic_load(&v->frames_dropped_ring) + atomic_load(&v->decode_errors);
    fb.latency_us = atomic_load(&v->latency_avg_us);
    fb.decode_fps_x10 = (uint16_t)atomic_load(&v->decode_fps_x10);
    sendto(v->sock, &fb, sizeof(fb), 0,
           (struct sockaddr *)&v->ps5_ctrl, sizeof(v->ps5_ctrl));
}

/* PONG: keep the offset from the fastest recent round trip (least queueing,
 * so the midpoint is closest to when the console read its clock). */
static void on_pong(viewer_t *v, const uint8_t *pkt, ssize_t n) {
    if (n < (ssize_t)sizeof(ps5s_pong_t)) return;
    const ps5s_pong_t *p = (const ps5s_pong_t *)pkt;
    uint64_t arrived = now_us64();
    if (arrived < p->viewer_us) return;
    uint32_t rtt = (uint32_t)(arrived - p->viewer_us);
    int64_t offset = (int64_t)p->ps5_us - (int64_t)((p->viewer_us + arrived) / 2);
    if (!atomic_load(&v->clock_synced) || rtt <= atomic_load(&v->best_rtt_us) ||
        arrived - v->best_rtt_at > 10000000ull) {
        atomic_store(&v->best_rtt_us, rtt);
        v->best_rtt_at = arrived;
        atomic_store(&v->clock_offset, offset);
        if (!atomic_exchange(&v->clock_synced, 1))
            fprintf(stderr, "[clock] synced, round trip %.2f ms\n", rtt / 1000.0);
    }
}

/* Complete the current frame: submit to decoder, advance. */
static void complete_frame(viewer_t *v) {
    frame_asm_t *f = &v->cur;
    if (f->slice_count == 0) return;
    if (f->got < f->slice_count) {
        /* missing slices: count the loss. If the frame was a keyframe we still
         * try to decode (partial keyframe is better than nothing); if not and
         * we lost too much, ask for an IDR so we recover cleanly. */
        atomic_fetch_add(&v->slices_lost, f->slice_count - f->got);
        if (!(f->frame_flags & PS5STREAM_FRAME_KEY) &&
            (f->slice_count - f->got) * 4 > f->slice_count) {
            atomic_store(&v->want_idr, 1);
        }
    }
    /* assemble contiguous AU from the slices we have, in index order */
    size_t w = 0;
    for (uint16_t i = 0; i < f->slice_count; i++) {
        if (!f->have[i]) continue;
        memmove(f->buf + w, f->buf + f->slice_off[i], f->slice_len[i]);
        w += f->slice_len[i];
    }
    f->len = w;
    atomic_store(&v->last_frame_seq, f->frame_seq);
    v->last_completed_seq = f->frame_seq;

    /* codec 0xff = RAW BGRX frame (Phase-B capture bring-up, no codec). Dump the
     * first complete one to a file for correctness inspection, then skip VT. */
    if (f->codec == 0xff) {
        static int saved = 0;
        if (!saved && f->len >= (size_t)f->width*f->height*4) {
            char path[64]; snprintf(path,sizeof(path),"/tmp/ps5s_raw_%ux%u.bgrx",f->width,f->height);
            FILE *rf = fopen(path,"wb");
            if (rf){ fwrite(f->buf,1,(size_t)f->width*f->height*4,rf); fclose(rf);
                     fprintf(stderr,"[raw] saved %s (%u bytes)\n",path,f->width*f->height*4); }
            saved = 1;
        }
        f->slice_count=0; f->got=0; f->len=0; memset(f->have,0,sizeof(f->have));
        return;
    }

    /* Publish into the ring for the decode thread. The recv thread must NOT
     * block in VideoToolbox here or it would miss packets during a burst. */
    if (f->len) {
        uint32_t head = atomic_load(&v->ring_head);
        uint32_t tail = atomic_load(&v->ring_tail);
        if (head - tail >= FRAME_RING) {
            /* ring full: decoder is behind. Drop the OLDEST undecoded frame
             * (advance tail) rather than this fresh one -- lower latency to
             * favour the newest frame. */
            atomic_fetch_add(&v->ring_tail, 1);
            atomic_fetch_add(&v->frames_dropped_ring, 1);
        }
        frame_asm_t *slot = &v->ring[head % FRAME_RING];
        memcpy(slot->buf, f->buf, f->len);
        slot->len = f->len; slot->frame_seq = f->frame_seq;
        slot->capture_us = f->capture_us; slot->frame_flags = f->frame_flags;
        slot->codec = f->codec; slot->width = f->width;
        slot->height = f->height; slot->fps = f->fps;
        atomic_store(&v->ring_head, head + 1);
        pthread_cond_signal(&v->ring_cond);
    }
    /* reset for next */
    f->slice_count = 0; f->got = 0; f->len = 0;
    memset(f->have, 0, sizeof(f->have));
}

/* Decode thread: drains the completed-frame ring into VideoToolbox. */
static void *decode_thread(void *arg) {
    viewer_t *v = (viewer_t *)arg;
    for (;;) {
        pthread_mutex_lock(&v->ring_lock);
        while (atomic_load(&v->ring_head) == atomic_load(&v->ring_tail))
            pthread_cond_wait(&v->ring_cond, &v->ring_lock);
        pthread_mutex_unlock(&v->ring_lock);

        uint32_t tail = atomic_load(&v->ring_tail);
        frame_asm_t *slot = &v->ring[tail % FRAME_RING];
        OSStatus ds = feed_decoder(v, slot);
        if (ds != noErr) {
            /* a frame that can't decode leaves the next ones without their
             * reference: ask for a keyframe instead of waiting for one */
            atomic_fetch_add(&v->decode_errors, 1);
            atomic_store(&v->want_idr, 1);
            if (getenv("PS5S_DEBUG"))
                fprintf(stderr, "[decode] seq=%u key=%d len=%zu feed_rc=%d\n", slot->frame_seq,
                        !!(slot->frame_flags & PS5STREAM_FRAME_KEY), slot->len, (int)ds);
        }
        atomic_fetch_add(&v->ring_tail, 1);
        if (getenv("PS5S_DEBUG")) {
            static int fc = 0;
            if ((fc++ % 60) == 0)
                fprintf(stderr, "[decode] seq=%u len=%zu feed_rc=%d\n",
                        slot->frame_seq, slot->len, (int)ds);
        }
    }
    return NULL;
}

static void on_video_packet(viewer_t *v, const uint8_t *pkt, ssize_t n) {
    if (n < (ssize_t)sizeof(ps5s_video_hdr_t)) return;
    const ps5s_video_hdr_t *h = (const ps5s_video_hdr_t *)pkt;
    const uint8_t *payload = pkt + sizeof(*h);
    if (n < (ssize_t)(sizeof(*h) + h->slice_bytes)) return;

    frame_asm_t *f = &v->cur;
    if (f->slice_count != 0 && h->frame_seq != f->frame_seq) {
        /* new frame began before current finished -> flush what we have */
        complete_frame(v);
    }
    if (f->slice_count == 0) {
        f->frame_seq = h->frame_seq;
        f->slice_count = h->slice_count;
        f->capture_us = h->capture_us;
        f->frame_flags = h->frame_flags;
        f->codec = h->codec;
        f->width = h->width; f->height = h->height; f->fps = h->fps;
        f->len = 0;
    }
    if (h->slice_index >= f->slice_count || h->slice_index >= MAX_SLICES) return;
    if (!f->have[h->slice_index]) {
        /* append raw bytes; remember where so complete_frame can order them */
        if (f->len + h->slice_bytes <= MAX_AU_BYTES) {
            f->slice_off[h->slice_index] = (uint32_t)f->len;
            f->slice_len[h->slice_index] = h->slice_bytes;
            memcpy(f->buf + f->len, payload, h->slice_bytes);
            f->len += h->slice_bytes;
            f->have[h->slice_index] = 1;
            f->got++;
        }
    }
    if (f->got == f->slice_count) complete_frame(v);
}

static void *recv_thread(void *arg) {
    viewer_t *v = (viewer_t *)arg;
    uint8_t pkt[2048];
    struct sockaddr_in from; socklen_t fl = sizeof(from);
    for (;;) {
        ssize_t n = recvfrom(v->sock, pkt, sizeof(pkt), 0,
                             (struct sockaddr *)&from, &fl);
        if (n < (ssize_t)sizeof(ps5s_prefix_t)) continue;
        const ps5s_prefix_t *p = (const ps5s_prefix_t *)pkt;
        if (p->magic != PS5STREAM_MAGIC || p->version != PS5STREAM_VERSION) continue;
        /* learn the console's address from its own packets (we may have
         * started by broadcasting) for the control channel */
        if (!atomic_load(&v->ps5_known)) {
            v->ps5_ctrl = from;
            v->ps5_ctrl.sin_port = htons(PS5STREAM_CTRL_PORT);
            v->have_ps5_addr = 1;
            atomic_store(&v->ps5_known, 1);
            char ip[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
            fprintf(stderr, "[net] console at %s\n", ip);
        }
        if (p->pkt_type == PS5STREAM_PKT_PONG) {
            on_pong(v, pkt, n);
        } else if (p->pkt_type == PS5STREAM_PKT_VIDEO) {
            if (getenv("PS5S_DEBUG")) {
                static int pc = 0;
                if ((pc++ % 200) == 0) fprintf(stderr, "[recv] video pkts=%d\n", pc);
            }
            on_video_packet(v, pkt, n);
        } else if (p->pkt_type == PS5STREAM_PKT_AUDIO) {
            on_audio_packet(pkt, n);
        }
    }
    return NULL;
}

/* ---- Annex-B parameter-set extraction + format description --------------- */
/* Walk Annex-B NALs (start codes 00 00 01 / 00 00 00 01). For H.264 collect
 * SPS(7)+PPS(8); for HEVC collect VPS(32)+SPS(33)+PPS(34). Build the format
 * description VT needs. Also rewrites the AU's start codes to 4-byte lengths
 * in-place so the same buffer feeds the decoder (AVCC/HVCC). */
static const uint8_t *find_start(const uint8_t *p, const uint8_t *end, int *sc_len) {
    /* Check the 4-byte start code FIRST: a 00 00 00 01 must be reported as a
     * 4-byte code at its true offset, not as 00 + a 3-byte 00 00 01, which
     * would shift the NAL header pointer and misread the NAL type. */
    for (const uint8_t *q = p; q + 3 <= end; q++) {
        if (q[0] != 0 || q[1] != 0) continue;
        if (q + 4 <= end && q[2] == 0 && q[3] == 1) { *sc_len = 4; return q; }
        if (q[2] == 1) { *sc_len = 3; return q; }
    }
    return NULL;
}

static int ensure_format(viewer_t *v, const frame_asm_t *f) {
    const uint8_t *p = f->buf, *end = f->buf + f->len;
    const uint8_t *ps[8]; size_t ps_len[8]; int n_ps = 0;
    int is_hevc = (f->codec == PS5STREAM_CODEC_HEVC);

    int sc; const uint8_t *s = find_start(p, end, &sc);
    while (s) {
        const uint8_t *nal = s + sc;
        int sc2; const uint8_t *nx = find_start(nal, end, &sc2);
        const uint8_t *nal_end = nx ? nx : end;
        if (nal < nal_end) {
            int type = is_hevc ? ((nal[0] >> 1) & 0x3f) : (nal[0] & 0x1f);
            int want = is_hevc ? (type == 32 || type == 33 || type == 34)
                               : (type == 7 || type == 8);
            if (want && n_ps < 8) { ps[n_ps] = nal; ps_len[n_ps] = nal_end - nal; n_ps++; }
        }
        s = nx; sc = sc2;   /* carry the NEXT start code's length forward */
    }
    if (n_ps < 2) return -1; /* no parameter sets in this AU */

    const uint8_t *pptrs[8]; size_t plens[8];
    for (int i = 0; i < n_ps; i++) { pptrs[i] = ps[i]; plens[i] = ps_len[i]; }

    OSStatus st;
    CMVideoFormatDescriptionRef fmt = NULL;
    if (is_hevc) {
        st = CMVideoFormatDescriptionCreateFromHEVCParameterSets(
            kCFAllocatorDefault, n_ps, pptrs, plens, 4, NULL, &fmt);
    } else {
        st = CMVideoFormatDescriptionCreateFromH264ParameterSets(
            kCFAllocatorDefault, n_ps, pptrs, plens, 4, &fmt);
    }
    if (getenv("PS5S_DEBUG")) {
        fprintf(stderr, "[fmt] hevc=%d n_ps=%d", is_hevc, n_ps);
        for (int i = 0; i < n_ps; i++)
            fprintf(stderr, " ps[%d]=%zuB(t%d)", i, plens[i],
                    is_hevc ? ((pptrs[i][0]>>1)&0x3f) : (pptrs[i][0]&0x1f));
        fprintf(stderr, " create_st=%d\n", (int)st);
    }
    if (st != noErr || !fmt) return -1;

    if (v->vt) { VTDecompressionSessionInvalidate(v->vt); CFRelease(v->vt); v->vt = NULL; }
    if (v->fmt) CFRelease(v->fmt);
    v->fmt = fmt;
    v->cfg_w = f->width; v->cfg_h = f->height; v->cfg_codec = f->codec;

    /* Ask VT for a hardware decoder, low-latency, NV12 output VT can hand to
     * Metal via IOSurface without a CPU copy. */
    NSDictionary *dec = @{
        (id)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @YES,
    };
    NSDictionary *img = @{
        (id)kCVPixelBufferMetalCompatibilityKey: @YES,
        (id)kCVPixelBufferPixelFormatTypeKey:
            @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
    };
    VTDecompressionOutputCallbackRecord cb = { decode_cb, v };
    st = VTDecompressionSessionCreate(kCFAllocatorDefault, v->fmt,
                                      (__bridge CFDictionaryRef)dec,
                                      (__bridge CFDictionaryRef)img, &cb, &v->vt);
    if (st != noErr) { v->vt = NULL; return -1; }
    /* low-latency: no frame reordering buffer */
    VTSessionSetProperty(v->vt, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
    return 0;
}

/* ---- present (SDL2) + HUD ------------------------------------------------- */
int main(int argc, char **argv) {
    @autoreleasepool {
        viewer_t *vp = calloc(1, sizeof(viewer_t)); if (!vp) return 1; viewer_t *const v = vp;
        pthread_mutex_init(&v->img_lock, NULL);
        pthread_mutex_init(&v->ring_lock, NULL);
        pthread_cond_init(&v->ring_cond, NULL);

        v->sock = socket(AF_INET, SOCK_DGRAM, 0);
        int rcvbuf = 8 * 1024 * 1024;
        setsockopt(v->sock, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
        struct sockaddr_in me = {0};
        me.sin_family = AF_INET; me.sin_addr.s_addr = INADDR_ANY;
        me.sin_port = htons(PS5STREAM_MEDIA_PORT);
        if (bind(v->sock, (struct sockaddr *)&me, sizeof(me)) != 0) {
            fprintf(stderr, "bind :%d failed\n", PS5STREAM_MEDIA_PORT); return 1;
        }
        /* The console's IP on argv[1] targets it directly; without one we
         * broadcast HELLO on the LAN until the console answers, then switch
         * to its address. */
        v->ps5_ctrl.sin_family = AF_INET;
        v->ps5_ctrl.sin_port = htons(PS5STREAM_CTRL_PORT);
        if (argc > 1 && inet_pton(AF_INET, argv[1], &v->ps5_ctrl.sin_addr) == 1) {
            v->have_ps5_addr = 1;
        } else {
            int on = 1;
            setsockopt(v->sock, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
            v->ps5_ctrl.sin_addr.s_addr = htonl(INADDR_BROADCAST);
            v->have_ps5_addr = 1;
            fprintf(stderr, "[net] looking for the console on the LAN\n");
        }

        int headless_mode = getenv("PS5S_HEADLESS") ? 1 : 0;
        SDL_Window *win = NULL; SDL_Renderer *ren = NULL;
        SDL_Texture *tex = NULL; int tex_w = 0, tex_h = 0;
        if (!headless_mode) {
            if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
            win = SDL_CreateWindow("Ghost Stream",
                SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1920, 1080,
                SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE);
            ren = SDL_CreateRenderer(win, -1,
                SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        }
        audio_init(!headless_mode && !getenv("PS5S_MUTE"));

        pthread_t th; pthread_create(&th, NULL, recv_thread, v);
        pthread_t dth; pthread_create(&dth, NULL, decode_thread, v);

        uint32_t last_hello = 0, last_feedback = 0, window_start = now_us();
        uint32_t window_decoded = 0, lat_n = 0; uint64_t lat_sum = 0;
        int running = 1;
        uint32_t start = now_us();
        int headless_secs = headless_mode && getenv("PS5S_SECS") ? atoi(getenv("PS5S_SECS")) : 0;
        while (running) {
            if (!headless_mode) {
                SDL_Event e;
                while (SDL_PollEvent(&e)) if (e.type == SDL_QUIT) running = 0;
            } else if (headless_secs && (int)((now_us() - start) / 1000000) >= headless_secs) {
                running = 0;
            }

            uint32_t t = now_us();
            if (t - last_hello > 500000) {
                send_hello(v);
                send_ping(v);
                last_hello = t;
            }
            if (t - last_feedback > 250000 || atomic_load(&v->want_idr)) {
                send_feedback(v, atomic_exchange(&v->want_idr, 0));
                last_feedback = t;
            }
            if (t - window_start >= 1000000) {  /* one-second measurement window */
                uint32_t decoded = v->decoded_total;
                atomic_store(&v->decode_fps_x10,
                             (uint32_t)((decoded - window_decoded) * 10000000ull / (t - window_start)));
                atomic_store(&v->latency_avg_us, lat_n ? (uint32_t)(lat_sum / lat_n) : 0);
                window_decoded = decoded; lat_sum = 0; lat_n = 0; window_start = t;
            }

            /* grab the latest decoded image, if any */
            CVImageBufferRef img = NULL; uint32_t cap_us = 0;
            pthread_mutex_lock(&v->img_lock);
            if (v->ready_img) { img = v->ready_img; v->ready_img = NULL; cap_us = v->ready_capture_us; }
            pthread_mutex_unlock(&v->img_lock);

            if (img) {
                size_t w = CVPixelBufferGetWidth(img), h = CVPixelBufferGetHeight(img);
                /* headless validation: log decoded frames + latency, no window.
                 * set PS5S_HEADLESS=1 to run the pipeline without presenting. */
                static int headless = -1, hcount = 0;
                if (headless < 0) headless = getenv("PS5S_HEADLESS") ? 1 : 0;
                if (headless) {
                    int64_t lat_us = latency_since_capture(v, cap_us);
                    if (lat_us > 0 && lat_us < 2000000) { lat_sum += (uint64_t)lat_us; lat_n++; }
                    double lat = lat_us / 1000.0;
                    if ((hcount++ % 15) == 0)
                        fprintf(stderr, "decoded frame %d  %zux%zu  lat~%.1fms  lost=%u\n",
                                hcount, w, h, lat, atomic_load(&v->slices_lost));
                    CVBufferRelease(img);
                    continue;
                }
                if (!tex || (int)w != tex_w || (int)h != tex_h) {
                    if (tex) SDL_DestroyTexture(tex);
                    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_NV12,
                        SDL_TEXTUREACCESS_STREAMING, (int)w, (int)h);
                    tex_w = (int)w; tex_h = (int)h;
                }
                CVPixelBufferLockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
                void *y = CVPixelBufferGetBaseAddressOfPlane(img, 0);
                void *uv = CVPixelBufferGetBaseAddressOfPlane(img, 1);
                int ys = (int)CVPixelBufferGetBytesPerRowOfPlane(img, 0);
                int uvs = (int)CVPixelBufferGetBytesPerRowOfPlane(img, 1);
                SDL_UpdateNVTexture(tex, NULL, y, ys, uv, uvs);
                CVPixelBufferUnlockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
                CVBufferRelease(img);

                SDL_RenderClear(ren);
                SDL_RenderCopy(ren, tex, NULL, NULL);
                SDL_RenderPresent(ren);

                /* Capture on the console -> on screen here, through the synced
                 * clocks: encode + network + decode + present. */
                int64_t lat_us = latency_since_capture(v, cap_us);
                if (lat_us > 0 && lat_us < 2000000) {
                    lat_sum += (uint64_t)lat_us; lat_n++;
                    atomic_store(&v->last_latency_ms, lat_us / 1000.0);
                }
            } else {
                SDL_Delay(1); /* nothing new; don't spin */
            }

            static uint32_t last_title = 0;
            if (!headless_mode && t - last_title > 500000) {
                char buf[160];
                snprintf(buf, sizeof(buf),
                    "Ghost Stream  %dx%d  %s  %.1f fps  %.0f ms  lost %u",
                    tex_w, tex_h, v->cfg_codec == PS5STREAM_CODEC_HEVC ? "HEVC" : "H.264",
                    atomic_load(&v->decode_fps_x10) / 10.0,
                    atomic_load(&v->latency_avg_us) / 1000.0, atomic_load(&v->slices_lost));
                SDL_SetWindowTitle(win, buf);
                last_title = t;
            }
        }
        send_bye(v);
        fprintf(stderr, "[final] decoded_total=%u slices_lost=%u last_seq=%u ring_drops=%u audio_frames=%u audio_dropped=%u audio_errors=%u\n",
                v->decoded_total, atomic_load(&v->slices_lost),
                atomic_load(&v->last_frame_seq), atomic_load(&v->frames_dropped_ring),
                atomic_load(&g_audio.frames), atomic_load(&g_audio.dropped), atomic_load(&g_audio.errors));
        if (!headless_mode) SDL_Quit();
        return 0;
    }
}

