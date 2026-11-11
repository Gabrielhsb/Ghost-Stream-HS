/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 theghostonline
 *
 * gs_view.c: Ghost Stream Viewer for Windows, Linux and macOS.
 *
 * UDP in (PS5STREAM_MEDIA_PORT) -> reassemble each frame -> FFmpeg decode, on the video hardware
 * where the system offers it (D3D11VA or DXVA2 on Windows, VAAPI on Linux, VideoToolbox on macOS)
 * and in software otherwise -> SDL2 present. AAC audio is decoded with FFmpeg and played through
 * SDL with a short queue, so sound stays as close to live as the picture.
 *
 * The protocol is proto/ps5stream_proto.h: HELLO every 500 ms (broadcast until the console answers),
 * PING/PONG for the clock, FEEDBACK 4x a second with the loss counters and keyframe requests.
 *
 *   gs_view [console-ip]
 *   keys: F or F11 fullscreen, Esc leaves fullscreen, Q quits
 *   env:  GS_SOFTWARE=1 software decode, GS_HEADLESS=1 [GS_SECS=n] decode without a window (tests)
 */
#define _GNU_SOURCE
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef int socklen_t;
#define CLOSESOCK closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#define CLOSESOCK close
#endif
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>

#include "../../proto/ps5stream_proto.h"

#define GS_VERSION "1.0.0"
#define MAX_SLICES 8192
#define MAX_AU_BYTES (8 * 1024 * 1024)
#define FRAME_RING 8
#define AUDIO_LOW_MS 50
#define AUDIO_HIGH_MS 140
#define AUDIO_BYTES_PER_MS (48 * 2 * 4)

/* ---- clock ------------------------------------------------------------------------------------- */

static uint64_t g_freq;
static uint64_t now_us64(void) {
    return (uint64_t)((double)SDL_GetPerformanceCounter() * 1e6 / (double)g_freq);
}

/* ---- state ------------------------------------------------------------------------------------- */

typedef struct {
    uint32_t frame_seq, capture_us;
    uint16_t slice_count, got;
    uint8_t frame_flags, codec;
    uint16_t width, height;
    size_t len;
    uint8_t *buf;                  /* MAX_AU_BYTES */
    uint8_t have[MAX_SLICES];
    uint32_t slice_off[MAX_SLICES];
    uint16_t slice_len[MAX_SLICES];
} frame_asm_t;

typedef struct {
    uint8_t *buf;                  /* MAX_AU_BYTES */
    size_t len;
    uint32_t frame_seq, capture_us;
    uint8_t frame_flags, codec;
} slot_t;

typedef struct {
    int sock;
    struct sockaddr_in ps5;        /* where HELLO/PING/FEEDBACK go */
    _Atomic int ps5_known;         /* learned from the console's own packets */

    _Atomic int64_t clock_offset;  /* console clock = ours + offset */
    _Atomic int clock_synced;
    _Atomic uint32_t best_rtt_us;
    uint64_t best_rtt_at;

    frame_asm_t cur;
    uint8_t *order;                /* complete_frame's ordering buffer */
    slot_t ring[FRAME_RING];
    _Atomic uint32_t ring_head, ring_tail;
    SDL_mutex *ring_lock;
    SDL_cond *ring_cond;

    _Atomic uint32_t slices_lost, last_frame_seq, want_idr, ring_drops, decode_errors;
    _Atomic uint32_t decoded_total, decode_fps_x10, latency_avg_us;
    _Atomic int width, height, codec, hw;

    SDL_mutex *img_lock;           /* the newest decoded picture, for the main thread */
    AVFrame *ready;
    uint32_t ready_capture_us;
    _Atomic int quit;
} viewer_t;

static viewer_t V;

static int64_t latency_since_capture(uint32_t capture_us) {
    if (!atomic_load(&V.clock_synced)) return -1;
    uint32_t console_now = (uint32_t)(now_us64() + atomic_load(&V.clock_offset));
    return (int32_t)(console_now - capture_us);
}

/* ---- control channel --------------------------------------------------------------------------- */

static void send_to_ps5(const void *p, int n) {
    sendto(V.sock, (const char *)p, n, 0, (struct sockaddr *)&V.ps5, sizeof V.ps5);
}

static void send_hello(void) {
    ps5s_hello_t h;
    memset(&h, 0, sizeof h);
    h.prefix = (ps5s_prefix_t){PS5STREAM_MAGIC, PS5STREAM_VERSION, PS5STREAM_PKT_HELLO, 0};
    send_to_ps5(&h, sizeof h);
}

static void send_ping(void) {
    ps5s_ping_t p;
    memset(&p, 0, sizeof p);
    p.prefix = (ps5s_prefix_t){PS5STREAM_MAGIC, PS5STREAM_VERSION, PS5STREAM_PKT_PING, 0};
    p.viewer_us = now_us64();
    send_to_ps5(&p, sizeof p);
}

static void send_bye(void) {
    ps5s_prefix_t p = {PS5STREAM_MAGIC, PS5STREAM_VERSION, PS5STREAM_PKT_BYE, 0};
    send_to_ps5(&p, sizeof p);
}

static void send_feedback(int req_idr) {
    if (!atomic_load(&V.ps5_known)) return;
    ps5s_feedback_t fb;
    memset(&fb, 0, sizeof fb);
    fb.prefix = (ps5s_prefix_t){PS5STREAM_MAGIC, PS5STREAM_VERSION, PS5STREAM_PKT_FEEDBACK, 0};
    fb.last_frame_seq = atomic_load(&V.last_frame_seq);
    fb.slices_lost = atomic_load(&V.slices_lost);
    fb.request_idr = req_idr ? 1 : 0;
    uint32_t rtt = atomic_load(&V.best_rtt_us);
    fb.measured_rtt_us = rtt > 65535 ? 65535 : (uint16_t)rtt;
    fb.frames_decoded = atomic_load(&V.decoded_total);
    fb.frames_dropped = atomic_load(&V.ring_drops) + atomic_load(&V.decode_errors);
    fb.latency_us = atomic_load(&V.latency_avg_us);
    fb.decode_fps_x10 = (uint16_t)atomic_load(&V.decode_fps_x10);
    send_to_ps5(&fb, sizeof fb);
}

/* PONG: keep the offset from the fastest recent round trip (least queueing). */
static void on_pong(const uint8_t *pkt, int n) {
    if (n < (int)sizeof(ps5s_pong_t)) return;
    ps5s_pong_t p;
    memcpy(&p, pkt, sizeof p);
    uint64_t arrived = now_us64();
    if (arrived < p.viewer_us) return;
    uint32_t rtt = (uint32_t)(arrived - p.viewer_us);
    int64_t offset = (int64_t)p.ps5_us - (int64_t)((p.viewer_us + arrived) / 2);
    if (!atomic_load(&V.clock_synced) || rtt <= atomic_load(&V.best_rtt_us) || arrived - V.best_rtt_at > 10000000ull) {
        atomic_store(&V.best_rtt_us, rtt);
        V.best_rtt_at = arrived;
        atomic_store(&V.clock_offset, offset);
        if (!atomic_exchange(&V.clock_synced, 1)) fprintf(stderr, "[clock] synced, round trip %.2f ms\n", rtt / 1000.0);
    }
}

/* ---- audio: AAC -> float PCM -> SDL queue ----------------------------------------------------------- */

static struct {
    AVCodecContext *ctx;
    AVPacket *pkt;
    AVFrame *frame;
    SDL_AudioDeviceID dev;
    int playing;
    float pcm[8192 * 2];
    _Atomic uint32_t frames, dropped, errors;
} A;

static int audio_init(int with_device) {
    const AVCodec *c = avcodec_find_decoder(AV_CODEC_ID_AAC);
    if (!c) return -1;
    A.ctx = avcodec_alloc_context3(c);
    static const uint8_t asc[2] = {0x11, 0x90};  /* AAC-LC, 48 kHz, stereo */
    A.ctx->extradata = av_mallocz(sizeof asc + AV_INPUT_BUFFER_PADDING_SIZE);
    memcpy(A.ctx->extradata, asc, sizeof asc);
    A.ctx->extradata_size = sizeof asc;
    A.ctx->sample_rate = 48000;
    av_channel_layout_default(&A.ctx->ch_layout, 2);
    if (avcodec_open2(A.ctx, c, NULL) < 0) { fprintf(stderr, "[audio] AAC decoder failed\n"); return -1; }
    A.pkt = av_packet_alloc();
    A.frame = av_frame_alloc();
    if (with_device) {
        SDL_AudioSpec want, have;
        SDL_zero(want);
        want.freq = 48000; want.format = AUDIO_F32SYS; want.channels = 2; want.samples = 512;
        A.dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (!A.dev) fprintf(stderr, "[audio] no output device: %s\n", SDL_GetError());
    }
    return 0;
}

static void on_audio_packet(const uint8_t *pkt, int n) {
    if (!A.ctx || n < (int)sizeof(ps5s_audio_hdr_t)) return;
    ps5s_audio_hdr_t h;
    memcpy(&h, pkt, sizeof h);
    if (h.codec != PS5STREAM_AUDIO_AAC || !h.bytes || (int)(sizeof h + h.bytes) > n) return;
    if (A.dev && SDL_GetQueuedAudioSize(A.dev) > AUDIO_HIGH_MS * AUDIO_BYTES_PER_MS) {
        atomic_fetch_add(&A.dropped, 1);
        return;
    }
    A.pkt->data = (uint8_t *)pkt + sizeof h;
    A.pkt->size = h.bytes;
    if (avcodec_send_packet(A.ctx, A.pkt) < 0) { atomic_fetch_add(&A.errors, 1); return; }
    while (avcodec_receive_frame(A.ctx, A.frame) == 0) {
        int ns = A.frame->nb_samples, ch = A.frame->ch_layout.nb_channels;
        if (ns > 8192) ns = 8192;
        if (A.frame->format == AV_SAMPLE_FMT_FLTP && ch >= 2) {
            const float *l = (const float *)A.frame->data[0], *r = (const float *)A.frame->data[1];
            for (int i = 0; i < ns; i++) { A.pcm[2 * i] = l[i]; A.pcm[2 * i + 1] = r[i]; }
        } else if (A.frame->format == AV_SAMPLE_FMT_FLT && ch >= 2) {
            memcpy(A.pcm, A.frame->data[0], (size_t)ns * 8);
        } else {
            atomic_fetch_add(&A.errors, 1);
            continue;
        }
        atomic_fetch_add(&A.frames, 1);
        if (!A.dev) continue;
        SDL_QueueAudio(A.dev, A.pcm, (Uint32)ns * 8);
        Uint32 queued = SDL_GetQueuedAudioSize(A.dev);
        if (!A.playing && queued >= AUDIO_LOW_MS * AUDIO_BYTES_PER_MS) {
            SDL_PauseAudioDevice(A.dev, 0);
            A.playing = 1;
        } else if (A.playing && queued == 0) {
            SDL_PauseAudioDevice(A.dev, 1);  /* ran dry: buffer up again */
            A.playing = 0;
        }
    }
}

/* ---- video decode ------------------------------------------------------------------------------- */

static struct {
    AVCodecContext *ctx;
    AVBufferRef *hw;
    enum AVPixelFormat hw_fmt;
    int codec;                     /* PS5STREAM_CODEC_* it was opened for */
    int have_key;
    AVPacket *pkt;
    AVFrame *frame, *sw;
} D;

static enum AVPixelFormat pick_format(AVCodecContext *c, const enum AVPixelFormat *fmts) {
    (void)c;
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
        if (*p == D.hw_fmt) return *p;
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
        if (*p == AV_PIX_FMT_YUV420P || *p == AV_PIX_FMT_YUVJ420P || *p == AV_PIX_FMT_NV12) return *p;
    return fmts[0];
}

static void decoder_close(void) {
    if (D.ctx) avcodec_free_context(&D.ctx);
    if (D.hw) av_buffer_unref(&D.hw);
    D.hw_fmt = AV_PIX_FMT_NONE;
    D.codec = 0;
    D.have_key = 0;
}

static int decoder_open(int codec) {
    decoder_close();
    const AVCodec *c = avcodec_find_decoder(codec == PS5STREAM_CODEC_HEVC ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
    if (!c) { fprintf(stderr, "[video] no %s decoder\n", codec == PS5STREAM_CODEC_HEVC ? "HEVC" : "H.264"); return -1; }
    D.ctx = avcodec_alloc_context3(c);
    D.ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    D.ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    D.ctx->get_format = pick_format;
    const char *hwname = "software";
    if (!getenv("GS_SOFTWARE")) {
        static const enum AVHWDeviceType types[] = {
#if defined(_WIN32)
            AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_DXVA2,
#elif defined(__APPLE__)
            AV_HWDEVICE_TYPE_VIDEOTOOLBOX,
#else
            AV_HWDEVICE_TYPE_VAAPI,
#endif
        };
        for (size_t t = 0; t < sizeof types / sizeof types[0] && !D.hw; t++) {
            enum AVPixelFormat fmt = AV_PIX_FMT_NONE;
            for (int i = 0;; i++) {
                const AVCodecHWConfig *cfg = avcodec_get_hw_config(c, i);
                if (!cfg) break;
                if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && cfg->device_type == types[t]) { fmt = cfg->pix_fmt; break; }
            }
            if (fmt == AV_PIX_FMT_NONE) continue;
            if (av_hwdevice_ctx_create(&D.hw, types[t], NULL, NULL, 0) < 0) { D.hw = NULL; continue; }
            D.hw_fmt = fmt;
            D.ctx->hw_device_ctx = av_buffer_ref(D.hw);
            hwname = av_hwdevice_get_type_name(types[t]);
        }
    }
    if (!D.hw) {
        /* One slice per frame from the console: slice threads would not help. A few frame threads
         * keep 4K software decoding up at the cost of their frames of delay. */
        int cpus = SDL_GetCPUCount();
        D.ctx->thread_type = FF_THREAD_FRAME;
        D.ctx->thread_count = cpus > 4 ? 4 : cpus;
    }
    if (avcodec_open2(D.ctx, c, NULL) < 0) { fprintf(stderr, "[video] decoder open failed\n"); decoder_close(); return -1; }
    D.codec = codec;
    atomic_store(&V.codec, codec);
    atomic_store(&V.hw, D.hw != NULL);
    fprintf(stderr, "[video] %s decoder, %s\n", codec == PS5STREAM_CODEC_HEVC ? "HEVC" : "H.264", hwname);
    return 0;
}

/* Hands a decoded picture (system memory) to the main thread; an unshown one is replaced. */
static void publish(AVFrame *f, uint32_t capture_us) {
    SDL_LockMutex(V.img_lock);
    if (!V.ready) V.ready = av_frame_alloc();
    else av_frame_unref(V.ready);
    av_frame_move_ref(V.ready, f);
    V.ready_capture_us = capture_us;
    SDL_UnlockMutex(V.img_lock);
}

static int decode(const slot_t *s) {
    if (s->codec != PS5STREAM_CODEC_H264 && s->codec != PS5STREAM_CODEC_HEVC) return 0;
    if (s->codec != D.codec && decoder_open(s->codec) != 0) return -1;
    int key = s->frame_flags & PS5STREAM_FRAME_KEY;
    if (!D.have_key && !key) return 0;  /* nothing to decode from until the first keyframe */
    D.have_key = 1;
    D.pkt->data = s->buf;
    D.pkt->size = (int)s->len;
    D.pkt->flags = key ? AV_PKT_FLAG_KEY : 0;
    int rc = avcodec_send_packet(D.ctx, D.pkt);
    if (rc < 0 && rc != AVERROR(EAGAIN)) return rc;
    for (;;) {
        rc = avcodec_receive_frame(D.ctx, D.frame);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return 0;
        if (rc < 0) return rc;
        AVFrame *out = D.frame;
        if (D.frame->format == D.hw_fmt) {
            av_frame_unref(D.sw);
            if (av_hwframe_transfer_data(D.sw, D.frame, 0) < 0) { av_frame_unref(D.frame); return -1; }
            out = D.sw;
        }
        atomic_store(&V.width, out->width);
        atomic_store(&V.height, out->height);
        atomic_fetch_add(&V.decoded_total, 1);
        publish(out, s->capture_us);
        av_frame_unref(D.frame);
    }
}

static int decode_thread(void *arg) {
    (void)arg;
    D.pkt = av_packet_alloc();
    D.frame = av_frame_alloc();
    D.sw = av_frame_alloc();
    while (!atomic_load(&V.quit)) {
        SDL_LockMutex(V.ring_lock);
        while (atomic_load(&V.ring_head) == atomic_load(&V.ring_tail) && !atomic_load(&V.quit))
            SDL_CondWaitTimeout(V.ring_cond, V.ring_lock, 250);
        SDL_UnlockMutex(V.ring_lock);
        if (atomic_load(&V.quit)) break;
        uint32_t tail = atomic_load(&V.ring_tail);
        slot_t *s = &V.ring[tail % FRAME_RING];
        if (decode(s) < 0) {
            /* a frame that can't decode leaves the next ones without their reference */
            atomic_fetch_add(&V.decode_errors, 1);
            atomic_store(&V.want_idr, 1);
            D.have_key = 0;
        }
        atomic_fetch_add(&V.ring_tail, 1);
    }
    decoder_close();
    return 0;
}

/* ---- reassembly ---------------------------------------------------------------------------------- */

static void complete_frame(void) {
    frame_asm_t *f = &V.cur;
    if (!f->slice_count) return;
    if (f->got < f->slice_count) {
        atomic_fetch_add(&V.slices_lost, f->slice_count - f->got);
        if (!(f->frame_flags & PS5STREAM_FRAME_KEY) && (f->slice_count - f->got) * 4 > f->slice_count)
            atomic_store(&V.want_idr, 1);
    }
    /* the slices we have, in index order */
    size_t w = 0;
    for (uint16_t i = 0; i < f->slice_count; i++) {
        if (!f->have[i]) continue;
        memcpy(V.order + w, f->buf + f->slice_off[i], f->slice_len[i]);
        w += f->slice_len[i];
    }
    atomic_store(&V.last_frame_seq, f->frame_seq);
    if (w) {
        uint32_t head = atomic_load(&V.ring_head), tail = atomic_load(&V.ring_tail);
        if (head - tail >= FRAME_RING) {
            /* the decoder is behind: drop the oldest frame, never the newest */
            atomic_fetch_add(&V.ring_tail, 1);
            atomic_fetch_add(&V.ring_drops, 1);
        }
        slot_t *s = &V.ring[head % FRAME_RING];
        memcpy(s->buf, V.order, w);
        s->len = w;
        s->frame_seq = f->frame_seq;
        s->capture_us = f->capture_us;
        s->frame_flags = f->frame_flags;
        s->codec = f->codec;
        atomic_store(&V.ring_head, head + 1);
        SDL_CondSignal(V.ring_cond);
    }
    f->slice_count = 0; f->got = 0; f->len = 0;
    memset(f->have, 0, sizeof f->have);
}

static void on_video_packet(const uint8_t *pkt, int n) {
    if (n < (int)sizeof(ps5s_video_hdr_t)) return;
    ps5s_video_hdr_t h;
    memcpy(&h, pkt, sizeof h);
    if (n < (int)(sizeof h + h.slice_bytes)) return;
    frame_asm_t *f = &V.cur;
    if (f->slice_count && h.frame_seq != f->frame_seq) complete_frame();  /* a new frame began */
    if (!f->slice_count) {
        f->frame_seq = h.frame_seq; f->slice_count = h.slice_count; f->capture_us = h.capture_us;
        f->frame_flags = h.frame_flags; f->codec = h.codec; f->width = h.width; f->height = h.height;
        f->len = 0;
    }
    if (h.slice_index >= f->slice_count || h.slice_index >= MAX_SLICES) return;
    if (!f->have[h.slice_index] && f->len + h.slice_bytes <= MAX_AU_BYTES) {
        f->slice_off[h.slice_index] = (uint32_t)f->len;
        f->slice_len[h.slice_index] = h.slice_bytes;
        memcpy(f->buf + f->len, pkt + sizeof h, h.slice_bytes);
        f->len += h.slice_bytes;
        f->have[h.slice_index] = 1;
        f->got++;
    }
    if (f->got == f->slice_count) complete_frame();
}

static int recv_thread(void *arg) {
    (void)arg;
    static uint8_t pkt[2048];
    while (!atomic_load(&V.quit)) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = (int)recvfrom(V.sock, (char *)pkt, sizeof pkt, 0, (struct sockaddr *)&from, &fl);
        if (n < (int)sizeof(ps5s_prefix_t)) continue;
        ps5s_prefix_t p;
        memcpy(&p, pkt, sizeof p);
        if (p.magic != PS5STREAM_MAGIC || p.version != PS5STREAM_VERSION) continue;
        if (!atomic_load(&V.ps5_known)) {
            /* the console's own packets give its address (we may have started by broadcasting) */
            V.ps5 = from;
            V.ps5.sin_port = htons(PS5STREAM_CTRL_PORT);
            atomic_store(&V.ps5_known, 1);
            char ip[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
            fprintf(stderr, "[net] console at %s\n", ip);
        }
        if (p.pkt_type == PS5STREAM_PKT_PONG) on_pong(pkt, n);
        else if (p.pkt_type == PS5STREAM_PKT_VIDEO) on_video_packet(pkt, n);
        else if (p.pkt_type == PS5STREAM_PKT_AUDIO) on_audio_packet(pkt, n);
    }
    return 0;
}

/* ---- main ---------------------------------------------------------------------------------------- */

static int open_socket(const char *ip) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return -1;
#endif
    V.sock = (int)socket(AF_INET, SOCK_DGRAM, 0);
    int big = 8 * 1024 * 1024, on = 1;
    setsockopt(V.sock, SOL_SOCKET, SO_RCVBUF, (const char *)&big, sizeof big);
#ifdef _WIN32
    DWORD tv = 250;
    setsockopt(V.sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
#else
    struct timeval tv = {0, 250000};
    setsockopt(V.sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#endif
    struct sockaddr_in me;
    memset(&me, 0, sizeof me);
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    me.sin_port = htons(PS5STREAM_MEDIA_PORT);
    if (bind(V.sock, (struct sockaddr *)&me, sizeof me) != 0) {
        fprintf(stderr, "Port %d is in use: is another viewer open?\n", PS5STREAM_MEDIA_PORT);
        return -1;
    }
    memset(&V.ps5, 0, sizeof V.ps5);
    V.ps5.sin_family = AF_INET;
    V.ps5.sin_port = htons(PS5STREAM_CTRL_PORT);
    if (ip && inet_pton(AF_INET, ip, &V.ps5.sin_addr) == 1) return 0;
    setsockopt(V.sock, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof on);
    V.ps5.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    fprintf(stderr, "[net] looking for the console on the network\n");
    return 0;
}

int main(int argc, char **argv) {
    const int headless = getenv("GS_HEADLESS") || getenv("PS5S_HEADLESS");
    const char *secs_env = getenv("GS_SECS") ? getenv("GS_SECS") : getenv("PS5S_SECS");
    const int secs = headless && secs_env ? atoi(secs_env) : 0;
    fprintf(stderr, "Ghost Stream Viewer %s\n", GS_VERSION);
    SDL_SetMainReady();

    if (SDL_Init(headless ? SDL_INIT_TIMER : (SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER)) != 0) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    g_freq = SDL_GetPerformanceFrequency();
    V.cur.buf = malloc(MAX_AU_BYTES);
    V.order = malloc(MAX_AU_BYTES);
    for (int i = 0; i < FRAME_RING; i++) V.ring[i].buf = malloc(MAX_AU_BYTES);
    V.ring_lock = SDL_CreateMutex();
    V.ring_cond = SDL_CreateCond();
    V.img_lock = SDL_CreateMutex();
    if (open_socket(argc > 1 ? argv[1] : NULL) != 0) return 1;
    audio_init(!headless && !getenv("GS_MUTE"));

    SDL_Window *win = NULL;
    SDL_Renderer *ren = NULL;
    SDL_Texture *tex = NULL;
    int tex_w = 0, tex_h = 0, tex_fmt = 0;
    if (!headless) {
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
        win = SDL_CreateWindow("Ghost Stream", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
                               SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE);
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!win || !ren) { fprintf(stderr, "SDL window: %s\n", SDL_GetError()); return 1; }
    }

    SDL_Thread *rt = SDL_CreateThread(recv_thread, "recv", NULL);
    SDL_Thread *dt = SDL_CreateThread(decode_thread, "decode", NULL);

    uint64_t start = now_us64(), last_hello = 0, last_fb = 0, window_start = start, last_title = 0;
    uint32_t window_decoded = 0, lat_n = 0, shown = 0;
    uint64_t lat_sum = 0;
    int running = 1;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = 0;
            else if (e.type == SDL_KEYDOWN) {
                SDL_Keycode k = e.key.keysym.sym;
                int fs = win && (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN_DESKTOP);
                if (k == SDLK_q) running = 0;
                else if ((k == SDLK_f || k == SDLK_F11) && win) SDL_SetWindowFullscreen(win, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
                else if (k == SDLK_ESCAPE && fs) SDL_SetWindowFullscreen(win, 0);
            }
        }
        if (secs && (now_us64() - start) / 1000000 >= (uint64_t)secs) running = 0;

        uint64_t t = now_us64();
        if (t - last_hello > 500000) { send_hello(); send_ping(); last_hello = t; }
        if (t - last_fb > 250000 || atomic_load(&V.want_idr)) { send_feedback(atomic_exchange(&V.want_idr, 0)); last_fb = t; }
        if (t - window_start >= 1000000) {
            uint32_t decoded = atomic_load(&V.decoded_total);
            atomic_store(&V.decode_fps_x10, (uint32_t)((decoded - window_decoded) * 10000000ull / (t - window_start)));
            atomic_store(&V.latency_avg_us, lat_n ? (uint32_t)(lat_sum / lat_n) : 0);
            if (headless && decoded)
                fprintf(stderr, "decoded %u (%.1f fps) %dx%d %s %s lat~%.1f ms lost=%u audio=%u\n", decoded,
                        atomic_load(&V.decode_fps_x10) / 10.0, atomic_load(&V.width), atomic_load(&V.height),
                        atomic_load(&V.codec) == PS5STREAM_CODEC_HEVC ? "HEVC" : "H.264", atomic_load(&V.hw) ? "hw" : "sw",
                        lat_n ? lat_sum / lat_n / 1000.0 : -1.0, atomic_load(&V.slices_lost), atomic_load(&A.frames));
            window_decoded = decoded; lat_sum = 0; lat_n = 0; window_start = t;
        }

        AVFrame *img = NULL;
        uint32_t cap = 0;
        SDL_LockMutex(V.img_lock);
        if (V.ready && V.ready->buf[0]) { img = av_frame_clone(V.ready); av_frame_unref(V.ready); cap = V.ready_capture_us; }
        SDL_UnlockMutex(V.img_lock);
        if (img) {
            int64_t lat = latency_since_capture(cap);
            if (lat > 0 && lat < 2000000) { lat_sum += (uint64_t)lat; lat_n++; }
            if (!headless) {
                int fmt = img->format == AV_PIX_FMT_NV12 ? SDL_PIXELFORMAT_NV12
                        : (img->format == AV_PIX_FMT_YUV420P || img->format == AV_PIX_FMT_YUVJ420P) ? SDL_PIXELFORMAT_IYUV : 0;
                if (fmt) {
                    if (!tex || img->width != tex_w || img->height != tex_h || fmt != tex_fmt) {
                        if (tex) SDL_DestroyTexture(tex);
                        tex = SDL_CreateTexture(ren, fmt, SDL_TEXTUREACCESS_STREAMING, img->width, img->height);
                        tex_w = img->width; tex_h = img->height; tex_fmt = fmt;
                        SDL_RenderSetLogicalSize(ren, tex_w, tex_h);  /* letterbox, keep the aspect */
                    }
                    if (fmt == SDL_PIXELFORMAT_NV12)
                        SDL_UpdateNVTexture(tex, NULL, img->data[0], img->linesize[0], img->data[1], img->linesize[1]);
                    else
                        SDL_UpdateYUVTexture(tex, NULL, img->data[0], img->linesize[0], img->data[1], img->linesize[1],
                                             img->data[2], img->linesize[2]);
                    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
                    SDL_RenderClear(ren);
                    SDL_RenderCopy(ren, tex, NULL, NULL);
                    SDL_RenderPresent(ren);
                    shown++;
                } else if (shown == 0) {
                    fprintf(stderr, "[video] picture format %d is not supported\n", img->format);
                    shown = 1;
                }
            }
            av_frame_free(&img);
        } else {
            SDL_Delay(1);
        }
        if (win && t - last_title > 500000) {
            char title[160];
            if (atomic_load(&V.decoded_total))
                snprintf(title, sizeof title, "Ghost Stream  %dx%d  %s%s  %.1f fps  %.0f ms  lost %u", tex_w, tex_h,
                         atomic_load(&V.codec) == PS5STREAM_CODEC_HEVC ? "HEVC" : "H.264", atomic_load(&V.hw) ? "" : " (software)",
                         atomic_load(&V.decode_fps_x10) / 10.0, atomic_load(&V.latency_avg_us) / 1000.0, atomic_load(&V.slices_lost));
            else
                snprintf(title, sizeof title, "Ghost Stream  %s", atomic_load(&V.ps5_known) ? "connected, press Start on the PS5" : "looking for the PS5");
            SDL_SetWindowTitle(win, title);
            last_title = t;
        }
    }
    send_bye();
    atomic_store(&V.quit, 1);
    SDL_CondSignal(V.ring_cond);
    SDL_WaitThread(dt, NULL);
    SDL_WaitThread(rt, NULL);
    fprintf(stderr, "[final] decoded=%u lost=%u ring_drops=%u decode_errors=%u audio_frames=%u audio_dropped=%u audio_errors=%u\n",
            atomic_load(&V.decoded_total), atomic_load(&V.slices_lost), atomic_load(&V.ring_drops),
            atomic_load(&V.decode_errors), atomic_load(&A.frames), atomic_load(&A.dropped), atomic_load(&A.errors));
    CLOSESOCK(V.sock);
    SDL_Quit();
    return 0;
}
