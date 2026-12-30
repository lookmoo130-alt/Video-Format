/* Small bridge between the page and FFmpeg / LAME, compiled to codecs.wasm.
   Reads files the browser cannot read itself, decodes their pictures and sound, and writes MP3, AAC and FLAC. */
#include <emscripten.h>
#include <math.h>
#include <string.h>
#include <stdarg.h>
#include <lame/lame.h>
#include "libavformat/avformat.h"
#include "libavcodec/avcodec.h"
#include "libavutil/channel_layout.h"
#include "libavutil/display.h"
#include "libavutil/imgutils.h"
#include "libavutil/intreadwrite.h"
#include "libavutil/opt.h"
#include "libavutil/pixdesc.h"
#include "libswresample/swresample.h"
#include "libswscale/swscale.h"
#define API EMSCRIPTEN_KEEPALIVE

EM_JS(int, js_read, (uint8_t *to, int n, double at), { return Module.readAt(to, n, at); });

/* ---------- growing text and byte buffers ---------- */
typedef struct { uint8_t *d; int n, cap; } Buf;
static void need(Buf *b, int more) { if (b->n + more > b->cap) { b->cap = (b->n + more) * 3 / 2 + 256; b->d = realloc(b->d, b->cap); } }
static void put(Buf *b, const void *p, int n) { need(b, n); memcpy(b->d + b->n, p, n); b->n += n; }
static void say(Buf *b, const char *f, ...) { va_list a; need(b, 1024); va_start(a, f); int n = vsnprintf((char *)b->d + b->n, 1000, f, a); va_end(a); b->n += n > 999 ? 999 : n; }
static void quote(Buf *b, const char *s) { say(b, "\""); for (; *s; s++) { unsigned char c = *s; if (c == '"' || c == '\\') { need(b, 2); b->d[b->n++] = '\\'; b->d[b->n++] = c; } else if (c < 32) say(b, "\\u%04x", c); else put(b, &c, 1); } say(b, "\""); }
static void tags(Buf *b, AVDictionary *m) { const AVDictionaryEntry *t = NULL; int k = 0; say(b, "{"); while ((t = av_dict_iterate(m, t))) { if (k++) say(b, ","); quote(b, t->key); say(b, ":"); quote(b, t->value); } say(b, "}"); }

/* ---------- reading a file ---------- */
static AVFormatContext *in; static double size, at; static Buf info; static AVPacket *pkt; static AVCodecParserContext *kinds[32]; static AVCodecContext *kindctx[32];
static int rd(void *o, uint8_t *b, int n) { if (at >= size) return AVERROR_EOF; if (n > size - at) n = size - at; int k = js_read(b, n, at); if (k <= 0) return AVERROR(EIO); at += k; return k; }
static int64_t sk(void *o, int64_t p, int w) { if (w & AVSEEK_SIZE) return size; w &= 3; double t = w == SEEK_SET ? p : w == SEEK_CUR ? at + p : size + p; if (t < 0) return AVERROR(EINVAL); at = t; return t; }
API void in_close(void) { for (int i = 0; i < 32; i++) { if (kinds[i]) av_parser_close(kinds[i]); kinds[i] = NULL; avcodec_free_context(&kindctx[i]); } if (in) { AVIOContext *io = in->pb; avformat_close_input(&in); if (io) { av_freep(&io->buffer); avio_context_free(&io); } } }
API int in_open(double bytes, const char *name) {
  av_log_set_level(AV_LOG_QUIET); in_close(); size = bytes; at = 0; if (!pkt) pkt = av_packet_alloc();
  in = avformat_alloc_context(); in->pb = avio_alloc_context(av_malloc(1 << 17), 1 << 17, 0, NULL, rd, NULL, sk); in->flags |= AVFMT_FLAG_CUSTOM_IO | AVFMT_FLAG_GENPTS; in->probesize = 20000000; in->max_analyze_duration = 15 * AV_TIME_BASE;
  AVIOContext *io = in->pb; int e = avformat_open_input(&in, name, NULL, NULL); if (e < 0) { av_freep(&io->buffer); avio_context_free(&io); in = NULL; return e; }
  e = avformat_find_stream_info(in, NULL); return e < 0 ? e : in->nb_streams;
}
API const char *in_info(void) {
  info.n = 0; say(&info, "{\"format\":\"%s\",\"seconds\":%f,\"start\":%f,\"tags\":", in->iformat->name, in->duration == AV_NOPTS_VALUE ? 0. : in->duration / 1e6, in->start_time == AV_NOPTS_VALUE ? 0. : in->start_time / 1e6); tags(&info, in->metadata); say(&info, ",\"streams\":[");
  for (int i = 0; i < in->nb_streams; i++) {
    AVStream *s = in->streams[i]; AVCodecParameters *c = s->codecpar; const AVCodecDescriptor *d = avcodec_descriptor_get(c->codec_id); const AVCodec *k = avcodec_find_decoder(c->codec_id); AVRational r = av_guess_sample_aspect_ratio(in, s, NULL), f = av_guess_frame_rate(in, s, NULL); double turn = 0;
    size_t n; int32_t *m = (int32_t *)av_stream_get_side_data(s, AV_PKT_DATA_DISPLAYMATRIX, &n); if (m) turn = -av_display_rotation_get(m); if (isnan(turn)) turn = 0;
    int bits = c->bits_per_raw_sample ? c->bits_per_raw_sample : c->bits_per_coded_sample, lossless = d && (d->props & AV_CODEC_PROP_LOSSLESS) && (!(d->props & AV_CODEC_PROP_LOSSY) || c->codec_id == AV_CODEC_ID_WAVPACK || (c->codec_id == AV_CODEC_ID_DTS && c->profile == FF_PROFILE_DTS_HD_MA)); /* these two can be either; their own depth is kept */
    say(&info, "%s{\"type\":\"%s\",\"codec\":\"%s\",\"dec\":\"%s\",\"id\":%d,\"tag\":%u,\"w\":%d,\"h\":%d,\"sar\":[%d,%d],\"rot\":%f,\"fps\":%f,\"rate\":%d,\"ch\":%d,\"bits\":%d,\"lossless\":%d,\"kbps\":%f,\"align\":%d,\"extra\":%u,\"extraSize\":%d,\"profile\":%d,\"on\":%d,\"cover\":%d,\"coverAt\":%u,\"coverSize\":%d,\"seconds\":%f,\"start\":%f,\"deep\":%d,\"trc\":%d,\"matrix\":%d,\"full\":%d,\"depth\":%d,\"tags\":",
      i ? "," : "", c->codec_type == AVMEDIA_TYPE_VIDEO ? "video" : c->codec_type == AVMEDIA_TYPE_AUDIO ? "audio" : "other", d ? d->name : "", k ? k->name : "", c->codec_id, c->codec_tag, c->width, c->height, r.num, r.den, turn, f.den ? av_q2d(f) : 0, c->sample_rate, c->ch_layout.nb_channels, bits, lossless, c->bit_rate / 1000., c->block_align, (unsigned)c->extradata, c->extradata_size, c->profile,
      !!(s->disposition & AV_DISPOSITION_DEFAULT), !!(s->disposition & AV_DISPOSITION_ATTACHED_PIC), (unsigned)s->attached_pic.data, s->attached_pic.size, s->duration == AV_NOPTS_VALUE ? 0. : s->duration * av_q2d(s->time_base), s->start_time == AV_NOPTS_VALUE ? 0. : s->start_time * av_q2d(s->time_base), c->format, c->color_trc, c->color_space, c->color_range == AVCOL_RANGE_JPEG, c->codec_type == AVMEDIA_TYPE_VIDEO && av_pix_fmt_desc_get(c->format) ? av_pix_fmt_desc_get(c->format)->comp[0].depth : 8);
    tags(&info, s->metadata); say(&info, "}");
  }
  say(&info, "]}"); need(&info, 1); info.d[info.n] = 0; return (char *)info.d;
}
/* what the next packet is: 8 numbers, stream, data, size, pts, dts, length (90 kHz ticks, NaN when unknown), whole picture, picture kind (1 I, 2 P, 3 B, 0 unknown) */
static double P[10];
API double *in_next(int kind) {
  av_packet_unref(pkt); int e = av_read_frame(in, pkt); if (e < 0) return NULL; int i = pkt->stream_index; AVStream *s = in->streams[i]; double k = av_q2d(s->time_base) * 90000;
  P[0] = i; P[1] = (unsigned)pkt->data; P[2] = pkt->size; P[3] = pkt->pts == AV_NOPTS_VALUE ? NAN : pkt->pts * k; P[4] = pkt->dts == AV_NOPTS_VALUE ? NAN : pkt->dts * k; P[5] = pkt->duration * k; P[6] = !!(pkt->flags & AV_PKT_FLAG_KEY); P[7] = 0; size_t sn = 0; uint8_t *sk = av_packet_get_side_data(pkt, AV_PKT_DATA_SKIP_SAMPLES, &sn); P[8] = sk && sn >= 8 ? AV_RL32(sk) : 0; P[9] = sk && sn >= 8 ? AV_RL32(sk + 4) : 0; /* samples a player leaves out at the start and at the end */
  if (kind && i < 32 && s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
    if (!kinds[i] && !kindctx[i]) { kindctx[i] = avcodec_alloc_context3(NULL); avcodec_parameters_to_context(kindctx[i], s->codecpar); kinds[i] = av_parser_init(s->codecpar->codec_id); if (kinds[i]) kinds[i]->flags |= PARSER_FLAG_COMPLETE_FRAMES; }
    if (kinds[i]) { uint8_t *o; int n; kinds[i]->pict_type = 0; av_parser_parse2(kinds[i], kindctx[i], &o, &n, pkt->data, pkt->size, pkt->pts, pkt->dts, -1); P[7] = kinds[i]->pict_type; if (P[7] > 3) P[7] = 2; }
  }
  return P;
}
API int in_seek(double sec) { return avformat_seek_file(in, -1, INT64_MIN, sec * AV_TIME_BASE, sec * AV_TIME_BASE, 0); }

/* ---------- decoding: pictures come out as I420 (or RGBA), sound as planar float ---------- */
typedef struct { uint8_t *hist[3]; int have, ended, hw, hh, half, over, weave, tff, hfull, hmatrix, hsn, hsd, htall, hprim; uint8_t *tall; int talln; double hpts[3]; uint16_t *deep; int deepn; uint8_t *pal; int palnew, cset, cm, cf, ctrc, cmat, cful; AVCodecContext *c; AVFrame *f, *g; struct SwsContext *sws; SwrContext *swr; Buf out; int late, rgba, sw, sh, sf, sr, sfmt, sch; } Dec;
static Dec *decs[64]; static double F[13]; static AVChannelLayout heard;
API int dec_new(const char *name, const uint8_t *extra, int n, int a, int b, int tag, int align, int bits, int kbps, int rgba) {
  int h = 0; while (h < 64 && decs[h]) h++; if (h == 64) return -1; const AVCodec *k = avcodec_find_decoder_by_name(name); if (!k) return -2;
  Dec *d = calloc(1, sizeof *d); d->c = avcodec_alloc_context3(k); d->rgba = rgba;
  if (k->type == AVMEDIA_TYPE_AUDIO) { d->c->sample_rate = a; av_channel_layout_default(&d->c->ch_layout, b); } else { d->c->width = d->c->coded_width = a; d->c->height = d->c->coded_height = b; }
  d->c->codec_tag = tag; d->c->block_align = align; d->c->bits_per_coded_sample = bits; d->c->bit_rate = kbps * 1000; d->c->pkt_timebase = (AVRational){1, 90000}; if (n) { d->c->extradata = av_mallocz(n + AV_INPUT_BUFFER_PADDING_SIZE); memcpy(d->c->extradata, extra, n); d->c->extradata_size = n; }
  if (avcodec_open2(d->c, k, NULL) < 0) { avcodec_free_context(&d->c); free(d); return -3; } d->f = av_frame_alloc(); d->g = av_frame_alloc(); decs[h] = d; return h;
}
/* a decoder for a stream of the open file, fed straight from in_next(), so padding marks at the ends are obeyed */
API int dec_stream(int i) { int h = 0; while (h < 64 && decs[h]) h++; if (h == 64) return -1; AVStream *s = in->streams[i]; const AVCodec *k = avcodec_find_decoder(s->codecpar->codec_id); if (!k) return -2; Dec *d = calloc(1, sizeof *d); d->c = avcodec_alloc_context3(k); avcodec_parameters_to_context(d->c, s->codecpar); d->c->pkt_timebase = s->time_base; if (avcodec_open2(d->c, k, NULL) < 0) { avcodec_free_context(&d->c); free(d); return -3; } d->f = av_frame_alloc(); d->g = av_frame_alloc(); decs[h] = d; return h; }
API int dec_take(int h, int end) { int e = avcodec_send_packet(decs[h]->c, end ? NULL : pkt); return e == AVERROR(EAGAIN) ? -11 : e < 0 ? -1 : 0; }
API void dec_color(int h, int matrix, int full) { decs[h]->cset = 1; decs[h]->cm = matrix; decs[h]->cf = full; } /* what the file around the picture says about its colours */
API void dec_said(int h, int trc, int matrix, int full) { decs[h]->ctrc = trc; decs[h]->cmat = matrix; decs[h]->cful = full; } /* what the file says about the colours, used where the pictures themselves say nothing (VP9 never names its brightness curve) */
API uint8_t *in_palette(void) { size_t n = 0; uint8_t *p = av_packet_get_side_data(pkt, AV_PKT_DATA_PALETTE, &n); return n == AVPALETTE_SIZE ? p : NULL; }
API void dec_palette(int h, const uint8_t *p) { Dec *d = decs[h]; d->pal = realloc(d->pal, AVPALETTE_SIZE); memcpy(d->pal, p, AVPALETTE_SIZE); d->palnew = 1; }
API void dec_free(int h) { Dec *d = decs[h]; if (!d) return; free(d->pal); avcodec_free_context(&d->c); av_frame_free(&d->f); av_frame_free(&d->g); sws_freeContext(d->sws); swr_free(&d->swr); free(d->out.d); free(d->deep); free(d->tall); for (int i = 0; i < 3; i++) free(d->hist[i]); free(d); decs[h] = NULL; }
static AVPacket *one; /* data must be freed by the caller; it is copied here with the padding decoders need */
API int dec_send(int h, const uint8_t *data, int n, double pts, int key) {
  Dec *d = decs[h]; if (!one) one = av_packet_alloc(); if (!data) return avcodec_send_packet(d->c, NULL);
  av_packet_unref(one); if (av_new_packet(one, n) < 0) return -1; memcpy(one->data, data, n); one->pts = one->dts = isnan(pts) ? AV_NOPTS_VALUE : llrint(pts); if (key) one->flags |= AV_PKT_FLAG_KEY; if (d->palnew) { uint8_t *q = av_packet_new_side_data(one, AV_PKT_DATA_PALETTE, AVPALETTE_SIZE); if (q) memcpy(q, d->pal, AVPALETTE_SIZE); d->palnew = 0; } int e = avcodec_send_packet(d->c, one); av_packet_unref(one); return e == AVERROR(EAGAIN) ? -11 : e < 0 ? -1 : 0;
}
API void dec_reset(int h) { avcodec_flush_buffers(decs[h]->c); decs[h]->have = decs[h]->ended = decs[h]->half = decs[h]->over = 0; decs[h]->palnew = !!decs[h]->pal; }
/* smooths the comb that moving things leave in interlaced pictures; still parts keep every line */
static void uncomb(uint8_t *p, int stride, int w, int h, uint8_t *t) {
  for (int y = 1; y + 1 < h; y += 2) { uint8_t *c = p + y * stride, *a = c - stride, *b = c + stride; for (int x = 0; x < w; x++) { int u = a[x] - c[x], v = b[x] - c[x], m = (a[x] + b[x] + 1) >> 1; t[x] = u * v > 60 ? m : c[x]; }
    for (int x = 1; x + 1 < w; x++) { int u = a[x] - c[x], v = b[x] - c[x]; if (t[x] == c[x] && u * v > 0 && (t[x - 1] != c[x - 1] || t[x + 1] != c[x + 1])) t[x] = (a[x] + b[x] + 1) >> 1; } memcpy(c, t, w); }
}

/* ---------- more than 8 bits, and HDR, into 8 bits ---------- */
static const uint8_t BAYER[8][8] = {{0,32,8,40,2,34,10,42},{48,16,56,24,50,18,58,26},{12,44,4,36,14,46,6,38},{60,28,52,20,62,30,54,22},{3,35,11,43,1,33,9,41},{51,19,59,27,49,17,57,25},{15,47,7,39,13,45,5,37},{63,31,55,23,61,29,53,21}};
static inline uint8_t dith(float v, int x, int y) { int q = (int)(v + (BAYER[y & 7][x & 7] + 0.5f) / 64.f); return q < 0 ? 0 : q > 255 ? 255 : q; }
static void shallow(const uint8_t *s, int ss, uint8_t *t, int ts, int w, int h, int bits) { /* fine patterns stand in for the steps in between, so skies do not band */
  int sh = bits - 8; for (int y = 0; y < h; y++) { const uint16_t *a = (const uint16_t *)(s + y * ss); uint8_t *o = t + y * ts; const uint8_t *b = BAYER[y & 7]; for (int x = 0; x < w; x++) { int v = (a[x] + ((b[x & 7] << sh) >> 6)) >> sh; o[x] = v > 255 ? 255 : v; } }
}
/* HDR (PQ or HLG, BT.2020) to ordinary BT.709 video: everything up to half of paper white stays as it is, brighter parts are bent so that 1000 nits becomes white. Worked out for every sample, with the three curves kept as tables */
static float lin(float e, int hlg) { e = e < 0 ? 0 : e > 1 ? 1 : e; if (hlg) return e <= 0.5f ? e * e / 3 : (expf((e - 0.55991073f) / 0.17883277f) + 0.28466892f) / 12; float p = powf(e, 1 / 78.84375f), n = p - 0.8359375f; return powf((n < 0 ? 0 : n) / (18.8515625f - 18.6875f * p), 1 / 0.1593017578125f) * 10000; }
static float bend(float x) { const float j = 0.5f, p = 1000 / 203.f; if (x <= j) return x; if (x >= p) return 1; float a = -j * j * (p - 1) / (j * j - 2 * j + p), b = (j * j - 2 * j * p + p) / (p - 1); return (b * b + 2 * b * j + j * j) / (b - a) * (x + a) / (x + b); }
static float bow(float v) { v = v < 0 ? 0 : v > 1 ? 1 : v; return v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1 / 2.4f) - 0.055f; }
#define NT 4096
static float *curve[2], *lift, *bowed; /* signal to light; what HLG multiplies by, over the root of the brightness; light to signal, over its root */
static void curves(int hlg) {
  if (!curve[hlg]) { float *t = curve[hlg] = malloc((NT + 2) * sizeof(float)); for (int i = 0; i <= NT; i++) t[i] = lin(i / (float)NT, hlg) / (hlg ? 1 : 203); t[NT + 1] = t[NT]; }
  if (!bowed) { bowed = malloc((NT + 2) * sizeof(float)); lift = malloc((NT + 2) * sizeof(float)); for (int i = 0; i <= NT; i++) { float q = i / (float)NT; bowed[i] = bow(q * q); lift[i] = 1000 / 203.f * powf(q, 0.4f); } bowed[NT + 1] = bowed[NT]; lift[NT + 1] = lift[NT]; }
}
static inline float look(const float *t, float v) { v = v > 0 ? v < 1 ? v * NT : NT : 0; int i = (int)v; return t[i] + (t[i + 1] - t[i]) * (v - i); }
static inline void tone(const float *t, int hlg, float y, float u, float v, float o[3]) { /* y, u, v as 10-bit codes */
  float Y = (y - 64) * (1 / 876.f), U = (u - 512) * (1 / 896.f), V = (v - 512) * (1 / 896.f), r = look(t, Y + 1.4746f * V), g = look(t, Y - 0.16455313f * U - 0.57135313f * V), b = look(t, Y + 1.8814f * U);
  if (hlg) { float s = 0.2627f * r + 0.678f * g + 0.0593f * b, k = look(lift, sqrtf(s)); r *= k; g *= k; b *= k; }
  float R = 1.660491f * r - 0.587641f * g - 0.07285f * b, G = -0.12455f * r + 1.1329f * g - 0.00835f * b, B = -0.018151f * r - 0.100579f * g + 1.11873f * b, m = R > G ? R > B ? R : B : G > B ? G : B, k = m > 0.5f ? bend(m) / m : 1;
  R *= k; G *= k; B *= k; R = look(bowed, sqrtf(R > 0 ? R : 0)); G = look(bowed, sqrtf(G > 0 ? G : 0)); B = look(bowed, sqrtf(B > 0 ? B : 0));
  float L = 0.2126f * R + 0.7152f * G + 0.0722f * B; o[0] = 16 + 219 * L; o[1] = 128 + 224 * (B - L) * (1 / 1.8556f); o[2] = 128 + 224 * (R - L) * (1 / 1.5748f);
}
/* the same for four samples side by side; every step and its order are those of tone(), so the result is the same */
#include <wasm_simd128.h>
#define V4(x) wasm_f32x4_splat(x)
#define MUL wasm_f32x4_mul
#define ADD wasm_f32x4_add
#define SUB wasm_f32x4_sub
static inline v128_t look4(const float *t, v128_t v) {
  v = wasm_v128_and(v, wasm_f32x4_gt(v, V4(0))); v = MUL(wasm_f32x4_pmin(v, V4(1)), V4(NT)); v128_t i = wasm_i32x4_trunc_sat_f32x4(v), f = SUB(v, wasm_f32x4_convert_i32x4(i));
  v128_t a = wasm_v128_load64_zero(t + wasm_i32x4_extract_lane(i, 0)), b = wasm_v128_load64_zero(t + wasm_i32x4_extract_lane(i, 2)); a = wasm_v128_load64_lane(t + wasm_i32x4_extract_lane(i, 1), a, 1); b = wasm_v128_load64_lane(t + wasm_i32x4_extract_lane(i, 3), b, 1);
  v128_t lo = wasm_i32x4_shuffle(a, b, 0, 2, 4, 6), hi = wasm_i32x4_shuffle(a, b, 1, 3, 5, 7); return ADD(lo, MUL(SUB(hi, lo), f));
}
static inline void tone4(const float *t, int hlg, v128_t y, v128_t u, v128_t v, v128_t o[3], int colour) {
  const float j = 0.5f, p = 1000 / 203.f, a = -j * j * (p - 1) / (j * j - 2 * j + p), b = (j * j - 2 * j * p + p) / (p - 1), c = (b * b + 2 * b * j + j * j) / (b - a);
  v128_t Y = MUL(SUB(y, V4(64)), V4(1 / 876.f)), U = MUL(SUB(u, V4(512)), V4(1 / 896.f)), V = MUL(SUB(v, V4(512)), V4(1 / 896.f)), r = look4(t, ADD(Y, MUL(V4(1.4746f), V))), g = look4(t, SUB(SUB(Y, MUL(V4(0.16455313f), U)), MUL(V4(0.57135313f), V))), bl = look4(t, ADD(Y, MUL(V4(1.8814f), U)));
  if (hlg) { v128_t k = look4(lift, wasm_f32x4_sqrt(ADD(ADD(MUL(V4(0.2627f), r), MUL(V4(0.678f), g)), MUL(V4(0.0593f), bl)))); r = MUL(r, k); g = MUL(g, k); bl = MUL(bl, k); }
  v128_t R = SUB(SUB(MUL(V4(1.660491f), r), MUL(V4(0.587641f), g)), MUL(V4(0.07285f), bl)), G = SUB(ADD(MUL(V4(-0.12455f), r), MUL(V4(1.1329f), g)), MUL(V4(0.00835f), bl)), B = ADD(SUB(MUL(V4(-0.018151f), r), MUL(V4(0.100579f), g)), MUL(V4(1.11873f), bl)), m = wasm_f32x4_max(wasm_f32x4_max(R, G), B);
  v128_t bent = wasm_f32x4_div(MUL(V4(c), ADD(m, V4(a))), ADD(m, V4(b))); bent = wasm_v128_bitselect(V4(1), bent, wasm_f32x4_ge(m, V4(p))); v128_t k = wasm_v128_bitselect(wasm_f32x4_div(bent, m), V4(1), wasm_f32x4_gt(m, V4(j))), z = V4(0);
  R = look4(bowed, wasm_f32x4_sqrt(wasm_f32x4_max(MUL(R, k), z))); G = look4(bowed, wasm_f32x4_sqrt(wasm_f32x4_max(MUL(G, k), z))); B = look4(bowed, wasm_f32x4_sqrt(wasm_f32x4_max(MUL(B, k), z)));
  v128_t L = ADD(ADD(MUL(V4(0.2126f), R), MUL(V4(0.7152f), G)), MUL(V4(0.0722f), B)); if (!colour) { o[0] = ADD(V4(16), MUL(V4(219), L)); return; }
  o[1] = ADD(V4(128), MUL(MUL(V4(224), SUB(B, L)), V4(1 / 1.8556f))); o[2] = ADD(V4(128), MUL(MUL(V4(224), SUB(R, L)), V4(1 / 1.5748f)));
}
static inline void dith4(v128_t v, const float *d, uint8_t *o) { v128_t q = wasm_i32x4_trunc_sat_f32x4(ADD(v, wasm_v128_load(d))); q = wasm_i16x8_narrow_i32x4(q, q); q = wasm_u8x16_narrow_i16x8(q, q); wasm_v128_store32_lane(o, q, 0); }
static void toned(uint8_t *const s[], const int ls[], int bits, int hlg, int w, int h, uint8_t *to[], int lt[]) {
  curves(hlg); const float *t = curve[hlg], k = 1024.f / (1 << bits); float q[3], d[2][8]; v128_t O[3]; const v128_t K = V4(k); int cw = w / 2, ch = h / 2; float *U = malloc((w + 8) * 2 * sizeof(float)), *V = U + w + 8;
  for (int y = 0; y < h; y++) { /* colour between its samples is the mean of the nearest ones */
    const uint16_t *a = (const uint16_t *)(s[0] + y * ls[0]); int c0 = y >> 1, c1 = y & 1 ? c0 + 1 : c0 - 1; if (c1 < 0) c1 = 0; if (c1 > ch - 1) c1 = ch - 1; const uint16_t *u0 = (const uint16_t *)(s[1] + c0 * ls[1]), *u1 = (const uint16_t *)(s[1] + c1 * ls[1]), *v0 = (const uint16_t *)(s[2] + c0 * ls[2]), *v1 = (const uint16_t *)(s[2] + c1 * ls[2]); uint8_t *o = to[0] + y * lt[0];
    for (int i = 0; i < cw; i++) { int j = i + 1 < cw ? i + 1 : i; U[2 * i] = (u0[i] * 6 + u1[i] * 2) * 0.125f * k; U[2 * i + 1] = ((u0[i] + u0[j]) * 3 + u1[i] + u1[j]) * 0.125f * k; V[2 * i] = (v0[i] * 6 + v1[i] * 2) * 0.125f * k; V[2 * i + 1] = ((v0[i] + v0[j]) * 3 + v1[i] + v1[j]) * 0.125f * k; }
    for (int x = 0; x < 8; x++) d[0][x] = (BAYER[y & 7][x] + 0.5f) / 64.f; int x = 0;
    for (; x + 4 <= w; x += 4) { tone4(t, hlg, MUL(wasm_f32x4_convert_i32x4(wasm_u32x4_load16x4(a + x)), K), wasm_v128_load(U + x), wasm_v128_load(V + x), O, 0); dith4(O[0], d[0] + (x & 4), o + x); }
    for (; x < w; x++) { tone(t, hlg, a[x] * k, U[x], V[x], q); o[x] = dith(q[0], x, y); }
  }
  for (int y = 0; y < ch; y++) { const uint16_t *a = (const uint16_t *)(s[0] + 2 * y * ls[0]), *b = (const uint16_t *)(s[0] + (2 * y + 1) * ls[0]), *u = (const uint16_t *)(s[1] + y * ls[1]), *v = (const uint16_t *)(s[2] + y * ls[2]); uint8_t *o = to[1] + y * lt[1], *p = to[2] + y * lt[2];
    for (int x = 0; x < 8; x++) { d[0][x] = (BAYER[y & 7][x] + 0.5f) / 64.f; d[1][x] = (BAYER[(y + 5) & 7][(x + 3) & 7] + 0.5f) / 64.f; } int x = 0;
    for (; x + 4 <= cw; x += 4) { v128_t l = wasm_i32x4_add(wasm_u32x4_extadd_pairwise_u16x8(wasm_v128_load(a + 2 * x)), wasm_u32x4_extadd_pairwise_u16x8(wasm_v128_load(b + 2 * x))); tone4(t, hlg, MUL(MUL(wasm_f32x4_convert_i32x4(l), V4(0.25f)), K), MUL(wasm_f32x4_convert_i32x4(wasm_u32x4_load16x4(u + x)), K), MUL(wasm_f32x4_convert_i32x4(wasm_u32x4_load16x4(v + x)), K), O, 1); dith4(O[1], d[0] + (x & 4), o + x); dith4(O[2], d[1] + (x & 4), p + x); }
    for (; x < cw; x++) { float l = (a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1]) * 0.25f * k; tone(t, hlg, l, u[x] * k, v[x] * k, q); o[x] = dith(q[1], x, y); p[x] = dith(q[2], x + 3, y + 5); } }
  free(U);
}

/* ---------- interlaced: each half picture becomes a whole one, with its lines filled in from the halves before and after (after bwdif, FFmpeg, LGPL) ---------- */
static inline int mx(int a, int b) { return a > b ? a : b; } static inline int mn(int a, int b) { return a < b ? a : b; }
static void bob(const uint8_t *p, const uint8_t *c, const uint8_t *n, const uint8_t *A, const uint8_t *B, uint8_t *o, int w, int h, int keep) { /* p, c, n: picture before, this, after; A and B hold the missing lines half a step earlier and later; keep: parity of the lines that stay */
  for (int y = 0; y < h; y++) {
    uint8_t *t = o + y * w; const uint8_t *l = c + y * w; if ((y & 1) == keep) { memcpy(t, l, w); continue; }
    int u1 = y > 0 ? -w : w, d1 = y + 1 < h ? w : -w, u2 = y > 1 ? -2 * w : 0, d2 = y + 2 < h ? 2 * w : 0, u3 = y > 2 ? -3 * w : u1, d3 = y + 3 < h ? 3 * w : d1, u4 = y > 3 ? -4 * w : u2, d4 = y + 4 < h ? 4 * w : d2; const uint8_t *a = A + y * w, *b = B + y * w, *q = p + y * w, *z = n + y * w;
    for (int x = 0; x < w; x++) {
      int e = l[x + u1], f = l[x + d1], d = (a[x] + b[x]) >> 1, t0 = abs(a[x] - b[x]), t1 = (abs(q[x + u1] - e) + abs(q[x + d1] - f)) >> 1, t2 = (abs(z[x + u1] - e) + abs(z[x + d1] - f)) >> 1, diff = mx(mx(t0 >> 1, t1), t2); if (!diff) { t[x] = d; continue; }
      int bb = ((a[x + u2] + b[x + u2]) >> 1) - e, ff = ((a[x + d2] + b[x + d2]) >> 1) - f, dc = d - e, de = d - f, hi = mx(mx(de, dc), mn(bb, ff)), lo = mn(mn(de, dc), mx(bb, ff)), v; diff = mx(mx(diff, lo), -hi);
      if (abs(e - f) > t0) v = (((5570 * (a[x] + b[x]) - 3801 * (a[x + u2] + b[x + u2] + a[x + d2] + b[x + d2]) + 1016 * (a[x + u4] + b[x + u4] + a[x + d4] + b[x + d4])) >> 2) + 4309 * (e + f) - 213 * (l[x + u3] + l[x + d3])) >> 13; else v = (5077 * (e + f) - 981 * (l[x + u3] + l[x + d3])) >> 13;
      v = v > d + diff ? d + diff : v < d - diff ? d - diff : v; t[x] = v < 0 ? 0 : v > 255 ? 255 : v;
    }
  }
}
/* a converter that puts colour samples where video keeps them: over the left one of each pair of pixels. Left to itself the library puts them between the two */
static struct SwsContext *scaler(int w, int h, int from, int to, int flags) {
  struct SwsContext *c = sws_alloc_context(); if (!c) return NULL; const AVPixFmtDescriptor *a = av_pix_fmt_desc_get(from), *b = av_pix_fmt_desc_get(to);
  av_opt_set_int(c, "srcw", w, 0); av_opt_set_int(c, "srch", h, 0); av_opt_set_int(c, "src_format", from, 0); av_opt_set_int(c, "dstw", w, 0); av_opt_set_int(c, "dsth", h, 0); av_opt_set_int(c, "dst_format", to, 0); av_opt_set_int(c, "sws_flags", flags, 0);
  int rgb = a->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL), jpeg = from == AV_PIX_FMT_YUVJ420P || from == AV_PIX_FMT_YUVJ422P || from == AV_PIX_FMT_YUVJ411P || from == AV_PIX_FMT_YUVJ440P; /* JPEG keeps them between the two, and is left as it was */
  if (b->log2_chroma_w == 1 && !(b->flags & AV_PIX_FMT_FLAG_RGB) && !jpeg) { if (!rgb && a->log2_chroma_w) av_opt_set_int(c, "src_h_chr_pos", 0, 0); av_opt_set_int(c, "dst_h_chr_pos", 0, 0); }
  if (sws_init_context(c, NULL, NULL) < 0) { sws_freeContext(c); return NULL; } return c;
}
/* weave: 0 smooth what the file marks as interlaced, 1 leave the lines alone, 2 two pictures from each */
API void dec_late(int h) { decs[h]->late = 1; } /* HDR pictures of 10 or 12 bits come out as they are, for shade() in other workers to bring down side by side */
API void dec_weave(int h, int weave, int tff) { decs[h]->weave = weave; decs[h]->tff = tff; }
static double *halves(Dec *d, int last) { /* the next of the two pictures of hist[1] */
  int w = d->hw, h = d->hh, cw = w / 2, ch = d->htall ? h : h / 2, second = d->half, keep = second ? d->tff : !d->tff; /* parity of the lines of this half: the top one has the even lines */
  uint8_t *p = d->have > 2 ? d->hist[0] : d->hist[1], *c = d->hist[1], *n = last ? d->hist[1] : d->hist[2]; need(&d->out, w * h * 3 / 2 + 64); uint8_t *o = d->out.d; int at = 0;
  if (d->htall) { /* colour with every line of its own: filled in at full height, halved afterwards, so the two moments are never mixed */
    if (d->talln < cw * h) { free(d->tall); d->tall = malloc((d->talln = cw * h) + 64); } bob(p, c, n, second ? c : p, second ? n : c, o, w, h, keep); at = w * h;
    for (int k = 0; k < 2; k++, at += cw * h) { bob(p + at, c + at, n + at, second ? c + at : p + at, second ? n + at : c + at, d->tall, cw, h, keep); uint8_t *t = o + w * h + k * cw * (h / 2); for (int y = 0; y < h / 2; y++) { const uint8_t *a = d->tall + 2 * y * cw, *b = a + cw; for (int x = 0; x < cw; x++) t[y * cw + x] = (a[x] + b[x] + ((x ^ y) & 1)) >> 1; } }
  } else for (int k = 0; k < 3; k++) { int a = k ? cw : w, b = k ? ch : h; bob(p + at, c + at, n + at, second ? c + at : p + at, second ? n + at : c + at, o + at, a, b, keep); at += a * b; }
  F[0] = 1; F[1] = (unsigned)o; F[2] = w; F[3] = h; F[4] = d->hpts[1]; F[5] = d->hfull; F[6] = d->hmatrix; F[7] = 1; F[8] = d->hsn; F[9] = d->hsd; F[10] = second; F[11] = d->hprim; d->half = !second; if (second) d->over = 0; return F;
}
/* a picture of 10 or 12 bits that the browser decoded: planes one after the other, brought down like the ones decoded here */
API void shade(const uint16_t *s, uint8_t *o, int w, int h, int bits, int trc) {
  int cw = w / 2, ch = h / 2, ls[4] = {w, cw, cw, 0}, lm[4] = {w * 2, cw * 2, cw * 2, 0}; uint8_t *to[4] = {o, o + w * h, o + w * h + cw * ch, 0}, *from[4] = {(uint8_t *)s, (uint8_t *)(s + w * h), (uint8_t *)(s + w * h + cw * ch), 0};
  if (trc) toned(from, lm, bits, trc == AVCOL_TRC_ARIB_STD_B67, w, h, to, ls); else for (int k = 0; k < 3; k++) shallow(from[k], lm[k], to[k], ls[k], k ? cw : w, k ? ch : h, bits);
}
API double *dec_next(int h) { /* 0 kind (1 picture, 2 sound), 1 data, 2 w or samples, 3 h or channels, 4 pts, 5 rate or full range, 6 matrix, 7 interlaced, 8 sar num, 9 sar den, 10 second half, 11 primaries */
  Dec *d = decs[h]; F[10] = F[11] = F[12] = 0; if (d->over) return halves(d, d->over == 2); again: av_frame_unref(d->f); int e = avcodec_receive_frame(d->c, d->f); if (e == AVERROR_EOF && d->weave == 2 && d->have && !d->ended) { /* the last one has nothing after it */ free(d->hist[0]); d->hist[0] = d->hist[1]; d->hist[1] = d->hist[2]; d->hist[2] = NULL; d->hpts[1] = d->hpts[2]; d->have = d->have > 1 ? 3 : 1; d->ended = 1; d->over = 2; d->half = 0; return halves(d, 1); } F[0] = e == AVERROR(EAGAIN) ? 0 : -1; if (e < 0) return F; AVFrame *f = d->f; int64_t t = f->pts != AV_NOPTS_VALUE ? f->pts : f->best_effort_timestamp; F[4] = t == AV_NOPTS_VALUE ? NAN : t; d->out.n = 0;
  if (d->c->codec_type == AVMEDIA_TYPE_VIDEO) {
    int w = d->rgba ? f->width : FFMAX(2, f->width & ~1), hh = d->rgba ? f->height : FFMAX(2, f->height & ~1), cw = (w + 1) / 2, ch = (hh + 1) / 2, fmt = f->format, full = f->color_range == AVCOL_RANGE_JPEG || fmt == AV_PIX_FMT_YUVJ420P || fmt == AV_PIX_FMT_YUVJ422P || fmt == AV_PIX_FMT_YUVJ444P; const AVPixFmtDescriptor *q = av_pix_fmt_desc_get(fmt); int rgb = q && (q->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL)), matrix = f->colorspace; if (f->color_range == AVCOL_RANGE_UNSPECIFIED && d->cful) full = 1; if ((matrix == AVCOL_SPC_UNSPECIFIED || matrix == 0) && d->cmat) matrix = d->cmat; if (q && q->nb_components < 3) full = 1; if (d->cset) { matrix = d->cm; full = d->cf; } if (rgb || matrix == AVCOL_SPC_RGB) matrix = !d->rgba && hh >= 720 ? 1 : 6; /* the one players take for this size when they do not look */
    int bytes = d->rgba ? w * hh * 4 : w * hh + 2 * cw * ch; need(&d->out, bytes + 64); uint8_t *to[4] = {d->out.d, d->out.d + w * hh, d->out.d + w * hh + cw * ch, 0}; int ls[4] = {w, cw, cw, 0}; if (d->rgba) { ls[0] = w * 4; to[1] = to[2] = 0; }
    int trc = f->color_trc; if ((trc == AVCOL_TRC_UNSPECIFIED || trc == 0) && d->ctrc) trc = d->ctrc;
    int tall = d->weave == 2 && !d->rgba && !rgb && q && q->nb_components >= 3 && !q->log2_chroma_h && trc != AVCOL_TRC_ARIB_STD_B67 && trc != AVCOL_TRC_SMPTE2084; if (tall) { need(&d->out, w * hh * 2 + 64); to[0] = d->out.d; to[1] = to[0] + w * hh; to[2] = to[1] + cw * hh; }
    int hlg = trc == AVCOL_TRC_ARIB_STD_B67, wide = !d->rgba && !full && !rgb && (hlg || trc == AVCOL_TRC_SMPTE2084), bits = fmt == AV_PIX_FMT_YUV420P10LE ? 10 : fmt == AV_PIX_FMT_YUV420P12LE ? 12 : 0;
    int late = wide && bits && d->late && !d->weave && !f->interlaced_frame;
    if (late) { need(&d->out, bytes * 2 + 64); uint8_t *t2[4] = {d->out.d, d->out.d + w * hh * 2, d->out.d + (w * hh + cw * ch) * 2, 0}; int l2[4] = {w * 2, cw * 2, cw * 2, 0}; for (int k = 0; k < 3; k++) av_image_copy_plane(t2[k], l2[k], f->data[k], f->linesize[k], l2[k], k ? ch : hh); F[12] = bits + (hlg ? 100 : 0); matrix = 1; }
    else if (wide) { /* HDR */
      if (bits) toned(f->data, f->linesize, bits, hlg, w, hh, to, ls);
      else { int n10 = w * hh + 2 * cw * ch; if (d->deepn < n10) { free(d->deep); d->deep = malloc((d->deepn = n10) * 2 + 64); } uint8_t *mid[4] = {(uint8_t *)d->deep, (uint8_t *)(d->deep + w * hh), (uint8_t *)(d->deep + w * hh + cw * ch), 0}; int lm[4] = {w * 2, cw * 2, cw * 2, 0};
        if (!d->sws || d->sw != w || d->sh != hh || d->sf != fmt || d->sr != 9) { sws_freeContext(d->sws); d->sws = scaler(w, hh, fmt, AV_PIX_FMT_YUV420P10LE, SWS_BICUBIC | SWS_ACCURATE_RND); d->sw = w; d->sh = hh; d->sf = fmt; d->sr = 9; if (!d->sws) { F[0] = -2; return F; } } sws_scale(d->sws, (const uint8_t **)f->data, f->linesize, 0, hh, mid, lm); toned(mid, lm, 10, hlg, w, hh, to, ls); }
      matrix = 1;
    } else if (bits && !d->rgba && !full) { shallow(f->data[0], f->linesize[0], to[0], w, w, hh, bits); shallow(f->data[1], f->linesize[1], to[1], cw, cw, ch, bits); shallow(f->data[2], f->linesize[2], to[2], cw, cw, ch, bits); }
    else if (!d->rgba && !full && fmt == AV_PIX_FMT_YUV420P) av_image_copy(to, ls, (const uint8_t **)f->data, f->linesize, AV_PIX_FMT_YUV420P, w, hh);
    else if (d->rgba && q && q->comp[0].depth > 8 && (rgb || q->nb_components < 3) && !(q->flags & AV_PIX_FMT_FLAG_PAL) && (int64_t)w * hh <= 40000000) { /* a deep picture in red, green and blue or in grey: rounded to 8 bits, where the converter would cut the low bits off */
      int n16 = w * hh * 4; if (d->deepn < n16) { free(d->deep); d->deep = malloc((size_t)(d->deepn = n16) * 2 + 64); } if (!d->deep) { d->deepn = 0; F[0] = -2; return F; } uint8_t *mid[4] = {(uint8_t *)d->deep, 0, 0, 0}; int lm[4] = {w * 8, 0, 0, 0};
      if (!d->sws || d->sw != w || d->sh != hh || d->sf != fmt || d->sr != 16 + full) { sws_freeContext(d->sws); d->sws = sws_getContext(w, hh, fmt, w, hh, AV_PIX_FMT_RGBA64LE, SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT | SWS_FULL_CHR_H_INP, NULL, NULL, NULL); d->sw = w; d->sh = hh; d->sf = fmt; d->sr = 16 + full;
        if (!d->sws) { F[0] = -2; return F; } const int *k = sws_getCoefficients(matrix == 1 ? SWS_CS_ITU709 : matrix == 9 ? SWS_CS_BT2020 : SWS_CS_ITU601); sws_setColorspaceDetails(d->sws, k, full || rgb, k, 1, 0, 1 << 16, 1 << 16); }
      sws_scale(d->sws, (const uint8_t **)f->data, f->linesize, 0, hh, mid, lm); const uint16_t *s = d->deep; uint8_t *o = to[0]; for (int i = 0; i < n16; i++) o[i] = (s[i] * 255u + 32767u) / 65535u;
    }
    else {
      if (!d->sws || d->sw != w || d->sh != hh || d->sf != fmt || d->sr != (full | tall << 1)) { sws_freeContext(d->sws); d->sws = scaler(w, hh, fmt, d->rgba ? AV_PIX_FMT_RGBA : tall ? AV_PIX_FMT_YUV422P : AV_PIX_FMT_YUV420P, SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT | SWS_FULL_CHR_H_INP); d->sw = w; d->sh = hh; d->sf = fmt; d->sr = full | tall << 1;
        if (!d->sws) { F[0] = -2; return F; } const int *k = sws_getCoefficients(matrix == 1 ? SWS_CS_ITU709 : matrix == 9 ? SWS_CS_BT2020 : SWS_CS_ITU601); sws_setColorspaceDetails(d->sws, k, full || rgb, k, d->rgba, 0, 1 << 16, 1 << 16); }
      sws_scale(d->sws, (const uint8_t **)f->data, f->linesize, 0, hh, to, ls); if (!d->rgba) full = 0;
    }
    if (f->interlaced_frame && !d->weave && !d->rgba && hh > 32) { uint8_t *t2 = malloc(w + 16); uncomb(to[0], w, w, hh, t2); if (q && q->log2_chroma_h) { uncomb(to[1], cw, cw, ch, t2); uncomb(to[2], cw, cw, ch, t2); } free(t2); }
    if (d->weave == 2 && !d->rgba) { /* held back until the one after it is known */
      if (d->have && (d->hw != w || d->hh != hh || d->htall != tall)) d->have = 0; d->hw = w; d->hh = hh; d->htall = tall; int hn = tall ? w * hh * 2 : w * hh * 3 / 2; d->hfull = full; d->hmatrix = matrix; d->hprim = wide ? 1 : f->color_primaries; d->hsn = f->sample_aspect_ratio.num; d->hsd = f->sample_aspect_ratio.den;
      free(d->hist[0]); d->hist[0] = d->hist[1]; d->hist[1] = d->hist[2]; d->hist[2] = malloc(hn + 64); memcpy(d->hist[2], d->out.d, hn); d->hpts[1] = d->hpts[2]; d->hpts[2] = F[4]; if (d->have < 3) d->have++; if (d->have < 2) goto again; d->over = 1; d->half = 0; return halves(d, 0);
    }
    F[0] = 1; F[1] = (unsigned)d->out.d; F[2] = w; F[3] = hh; F[5] = full; F[6] = matrix; F[7] = f->interlaced_frame; F[8] = f->sample_aspect_ratio.num; F[9] = f->sample_aspect_ratio.den; F[11] = wide ? 1 : f->color_primaries; return F;
  }
  int n = f->nb_samples, c = f->ch_layout.nb_channels; if (!d->swr || d->sfmt != f->format || d->sr != f->sample_rate || d->sch != c) { swr_free(&d->swr); AVChannelLayout l; if (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&l, c); else { memset(&l, 0, sizeof l); av_channel_layout_copy(&l, &f->ch_layout); } if (swr_alloc_set_opts2(&d->swr, &l, AV_SAMPLE_FMT_FLTP, f->sample_rate, &l, f->format, f->sample_rate, 0, NULL) < 0 || swr_init(d->swr) < 0) { F[0] = -2; return F; } d->sfmt = f->format; d->sr = f->sample_rate; d->sch = c; heard = l; }
  need(&d->out, n * c * 4 + 64); uint8_t *to[64]; for (int i = 0; i < c && i < 64; i++) to[i] = d->out.d + i * n * 4; swr_convert(d->swr, to, n, (const uint8_t **)f->extended_data, n);
  F[0] = 2; F[1] = (unsigned)d->out.d; F[2] = n; F[3] = c; F[5] = f->sample_rate; return F;
}

/* ---------- writing sound: 0 MP3, 1 AAC (raw frames), 2 FLAC, 3 WAV samples ---------- */
typedef struct { int kind, ch, rate, bits, per; lame_t l; AVCodecContext *c; AVFrame *f; int fill; Buf out, sizes; int64_t n; } Enc; static Enc *enc;
API void enc_close(void) { if (!enc) return; if (enc->l) lame_close(enc->l); avcodec_free_context(&enc->c); av_frame_free(&enc->f); free(enc->out.d); free(enc->sizes.d); free(enc); enc = NULL; }
API int enc_open(int kind, int rate, int ch, int kbps, int bits) {
  enc_close(); Enc *e = enc = calloc(1, sizeof *e); e->kind = kind; e->rate = rate; e->ch = ch; e->bits = bits;
  if (kind == 0) { e->l = lame_init(); lame_set_in_samplerate(e->l, rate); lame_set_out_samplerate(e->l, rate); lame_set_num_channels(e->l, ch); lame_set_mode(e->l, ch == 1 ? MONO : JOINT_STEREO); lame_set_VBR(e->l, vbr_off); lame_set_brate(e->l, kbps); lame_set_quality(e->l, 3); lame_set_bWriteVbrTag(e->l, 1); lame_set_write_id3tag_automatic(e->l, 0); return lame_init_params(e->l) < 0 ? -1 : 1152; }
  if (kind == 3) return 4096; const AVCodec *k = avcodec_find_encoder(kind == 1 ? AV_CODEC_ID_AAC : AV_CODEC_ID_FLAC); e->c = avcodec_alloc_context3(k); e->c->sample_rate = rate; av_channel_layout_default(&e->c->ch_layout, ch); e->c->time_base = (AVRational){1, rate}; e->c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  if (kind == 1) { e->c->sample_fmt = AV_SAMPLE_FMT_FLTP; e->c->bit_rate = kbps * 1000; av_opt_set_int(e->c->priv_data, "aac_pns", 0, 0); /* made-up noise in place of the real one smears every sharp hit */ } else { e->c->sample_fmt = bits > 16 ? AV_SAMPLE_FMT_S32 : AV_SAMPLE_FMT_S16; e->c->bits_per_raw_sample = bits > 16 ? 24 : 16; e->c->compression_level = 5; }
  if (avcodec_open2(e->c, k, NULL) < 0) return -1; e->per = e->c->frame_size; e->f = av_frame_alloc(); e->f->nb_samples = e->per; e->f->format = e->c->sample_fmt; e->f->sample_rate = rate; av_channel_layout_copy(&e->f->ch_layout, &e->c->ch_layout); return av_frame_get_buffer(e->f, 0) < 0 ? -1 : e->per;
}
static uint8_t head[64]; static int headn;
static void drain(Enc *e) { AVPacket *p = av_packet_alloc(); while (avcodec_receive_packet(e->c, p) >= 0) { size_t n; uint8_t *x = av_packet_get_side_data(p, AV_PKT_DATA_NEW_EXTRADATA, &n); if (x && n <= 64) { memcpy(head, x, n); headn = n; } if (p->size) { put(&e->out, p->data, p->size); int z[2] = {p->size, p->duration}; put(&e->sizes, z, 8); } av_packet_unref(p); } av_packet_free(&p); }
static inline float lim(float v) { return v > 1 ? 1 : v < -1 ? -1 : v != v ? 0 : v; }
static void send(Enc *e) { if (e->kind == 2) e->f->nb_samples = e->fill; e->f->pts = e->n; e->n += e->fill; e->fill = 0; avcodec_send_frame(e->c, e->f); drain(e); av_frame_make_writable(e->f); e->f->nb_samples = e->per; }
API void enc_push(const float *s, int n, int stride) { /* planar, stride samples from one channel to the next */
  Enc *e = enc; int c = e->ch;
  if (e->kind == 0) { static float *t; static int tn; if (tn < n * 2) t = realloc(t, (tn = n * 2) * 4); for (int i = 0; i < n * (c > 1 ? 2 : 1); i++) t[i] = lim(i < n ? s[i] : s[stride + i - n]); need(&e->out, n * 5 / 4 + 7200 + n); int k = lame_encode_buffer_ieee_float(e->l, t, c > 1 ? t + n : t, n, e->out.d + e->out.n, e->out.cap - e->out.n); if (k > 0) e->out.n += k; e->n += n; return; }
  if (e->kind == 3) { int w = e->bits / 8; need(&e->out, n * c * w); uint8_t *o = e->out.d + e->out.n; for (int i = 0; i < n; i++) for (int k = 0; k < c; k++) { float v = s[k * stride + i]; if (e->bits == 32) { memcpy(o, &v, 4); o += 4; } else if (e->bits == 24) { int q = av_clip(lrintf(v * 8388608.f), -8388608, 8388607); *o++ = q; *o++ = q >> 8; *o++ = q >> 16; } else { int q = av_clip(lrintf(v * 32768.f), -32768, 32767); *o++ = q; *o++ = q >> 8; } } e->out.n = o - e->out.d; e->n += n; return; }
  for (int i = 0; i < n;) { int m = FFMIN(n - i, e->per - e->fill); for (int k = 0; k < c; k++) { const float *p = s + k * stride + i; if (e->kind == 1) { float *o = (float *)e->f->extended_data[k] + e->fill; for (int j = 0; j < m; j++) o[j] = lim(p[j]); } else if (e->bits > 16) { int32_t *o = (int32_t *)e->f->data[0] + e->fill * c + k; for (int j = 0; j < m; j++) o[j * c] = av_clip(lrintf(p[j] * 8388608.f), -8388608, 8388607) * 256; } else { int16_t *o = (int16_t *)e->f->data[0] + e->fill * c + k; for (int j = 0; j < m; j++) o[j * c] = av_clip(lrintf(p[j] * 32768.f), -32768, 32767); } } e->fill += m; i += m; if (e->fill == e->per) send(e); }
}
API void enc_end(void) {
  Enc *e = enc; if (e->kind == 0) { need(&e->out, 7200); int k = lame_encode_flush(e->l, e->out.d + e->out.n, e->out.cap - e->out.n); if (k > 0) e->out.n += k; headn = 0; }
  else if (e->kind < 3) { if (e->fill) { if (e->kind == 1) for (int k = 0; k < e->ch; k++) memset((float *)e->f->extended_data[k] + e->fill, 0, (e->per - e->fill) * 4); send(e); } avcodec_send_frame(e->c, NULL); drain(e); }
}
API int enc_lametag(uint8_t *to, int n) { return lame_get_lametag_frame(enc->l, to, n); }
API uint8_t *enc_out(void) { return enc->out.d; } API int enc_outn(void) { int n = enc->out.n; enc->out.n = 0; return n; }
API int *enc_sizes(void) { return (int *)enc->sizes.d; } API int enc_sizesn(void) { int n = enc->sizes.n / 8; enc->sizes.n = 0; return n; }
API uint8_t *enc_head(void) { if (enc->kind == 2 && headn) return head; return enc->c ? enc->c->extradata : NULL; } API int enc_headn(void) { return enc->kind == 2 && headn ? headn : enc->c ? enc->c->extradata_size : 0; }
API int enc_delay(void) { return enc->c ? enc->c->initial_padding : 0; }

/* ---------- changing rate and channels ---------- */
static SwrContext *mix; static Buf mixed; static int mixch;
API int mix_open(int rate, int ch, int torate, int toch) { swr_free(&mix); AVChannelLayout a, b; if (heard.nb_channels == ch && heard.order == AV_CHANNEL_ORDER_NATIVE) a = heard; else av_channel_layout_default(&a, ch); /* which speaker each channel is, as the file says */ av_channel_layout_default(&b, toch); mixch = toch; if (swr_alloc_set_opts2(&mix, &b, AV_SAMPLE_FMT_FLTP, torate, &a, AV_SAMPLE_FMT_FLTP, rate, 0, NULL) < 0) return -1; av_opt_set_int(mix, "filter_size", 64, 0); return swr_init(mix); }
API int mix_push(const float *s, int n, int stride, int ch, int room) { const uint8_t *from[64]; uint8_t *to[64]; for (int i = 0; i < ch && i < 64; i++) from[i] = (const uint8_t *)(s + i * stride); need(&mixed, room * mixch * 4); for (int i = 0; i < mixch; i++) to[i] = mixed.d + i * room * 4; return swr_convert(mix, to, room, s ? from : NULL, n); }
API float *mix_out(void) { return (float *)mixed.d; }
API uint8_t *mem_new(int n) { return malloc(n); } API void mem_free(void *p) { free(p); }
int main(void) { return 0; }
