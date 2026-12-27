/* Camera RAW for the page: LibRaw reads and demosaics, libjxl reads JPEG XL tiles, this file does the rest:
   the picture is developed piece by piece (so a 50 megapixel one does not need gigabytes), the phone's own lens maps are applied,
   and brightness, contrast and colour are fitted to the picture that the camera itself stored inside the file. */
#include "libraw/libraw.h"
#include "jpeglib.h"
#include "jxl/decode.h"
#include <emscripten.h>
#include <setjmp.h>
#include <math.h>
#include <string>
#include <vector>
#include <algorithm>
#define API extern "C" EMSCRIPTEN_KEEPALIVE
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef std::vector<float> vf;

static const u8 *F; static size_t FN;            // the file
static int gRow = 1, gCol = 1;                   // JPEG XL tiles of a colour filter array: stored as separate small planes

/* ---------- JPEG XL ---------- */
static bool jxl_read(const u8 *d, size_t n, vf &px, u32 &w, u32 &h, int planes, int &bits, bool &flt) {
  JxlDecoder *dec = JxlDecoderCreate(nullptr); if (!dec) return false; bool ok = false; JxlBasicInfo bi; JxlPixelFormat pf = { (u32)planes, JXL_TYPE_FLOAT, JXL_NATIVE_ENDIAN, 0 };
  JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE); JxlDecoderSetKeepOrientation(dec, JXL_TRUE); JxlDecoderSetInput(dec, d, n);
  for (;;) {
    JxlDecoderStatus s = JxlDecoderProcessInput(dec);
    if (s == JXL_DEC_BASIC_INFO) { if (JxlDecoderGetBasicInfo(dec, &bi) != JXL_DEC_SUCCESS || !bi.xsize || !bi.ysize || (unsigned long long)bi.xsize * bi.ysize > 300000000ull) break; w = bi.xsize; h = bi.ysize; bits = bi.bits_per_sample; flt = bi.exponent_bits_per_sample > 0; }
    else if (s == JXL_DEC_NEED_IMAGE_OUT_BUFFER) { size_t z = 0; if (JxlDecoderImageOutBufferSize(dec, &pf, &z) != JXL_DEC_SUCCESS) break; px.resize(z / 4); if (JxlDecoderSetImageOutBuffer(dec, &pf, px.data(), z) != JXL_DEC_SUCCESS) break; }
    else if (s == JXL_DEC_FULL_IMAGE) { ok = true; break; } else break;
  }
  JxlDecoderDestroy(dec); return ok;
}
bool jxl_tile(INT64 at, unsigned w, unsigned h, int planes, unsigned short *to) {
  if (at < 0 || (size_t)at >= FN) return false; vf px; u32 iw = 0, ih = 0; int bits = 16; bool flt = false; if (!jxl_read(F + at, FN - at, px, iw, ih, planes, bits, flt)) return false;
  const float k = flt || bits > 16 ? 65535.f : float((1u << bits) - 1); const u32 cw = std::min(w, iw), ch = std::min(h, ih); memset(to, 0, size_t(w) * h * planes * 2);
  auto spot = [](u32 i, u32 n, u32 f) { return f < 2 ? i : [&] { u32 q = 0; for (u32 k = 0; k < i % f; k++) q += (n - k + f - 1) / f; return q + i / f; }(); }; // where line i of n was put
  for (u32 y = 0; y < ch; y++) { const float *s = px.data() + size_t(spot(y, ih, gRow)) * iw * planes; for (u32 x = 0; x < cw; x++) { const float *p = s + size_t(spot(x, iw, gCol)) * planes; for (int c = 0; c < planes; c++) { float v = p[c] * k + 0.5f; to[(size_t(y) * w + x) * planes + c] = v <= 0 ? 0 : v >= 65535.f ? 65535 : (u16)v; } } }
  return true;
}

/* ---------- small helpers for TIFF and for the big-endian lists of DNG ---------- */
struct Tiff { bool le; u32 u(size_t p, int n) const { u32 v = 0; if (p + n > FN) return 0; for (int i = 0; i < n; i++) v |= u32(F[p + i]) << (8 * (le ? i : n - 1 - i)); return v; }
  float f(size_t p) const { u32 v = u(p, 4); float r; memcpy(&r, &v, 4); return r; } double d(size_t p) const { u32 a = u(p, 4), b = u(p + 4, 4); unsigned long long v = le ? ((unsigned long long)b << 32) | a : ((unsigned long long)a << 32) | b; double r; memcpy(&r, &v, 8); return r; } };
struct Be { const u8 *p; size_t n, at = 0; u32 u() { if (at + 4 > n) { at = n + 1; return 0; } u32 v = (p[at] << 24) | (p[at + 1] << 16) | (p[at + 2] << 8) | p[at + 3]; at += 4; return v; } double d() { unsigned long long v = u(); v = (v << 32) | u(); double r; memcpy(&r, &v, 8); return r; } float f() { u32 v = u(); float r; memcpy(&r, &v, 4); return r; } };

struct Local { int V = 0, H = 0, N = 0; double sv, sh, ov, oh; float w[5], gamma = 1; vf t; };   // ProfileGainTableMap: brightness by place
struct Gain { u32 t, l, b, r, plane, planes, rp, cp, V, H, P; double sv, sh, ov, oh; vf g; };       // GainMap: lens shading
struct Warp { int n = 0; double k[4][6], cx, cy; };
struct Vig { double k[5], cx, cy; };

struct Core : LibRaw { using LibRaw::imgdata; using LibRaw::libraw_internal_data; Core() : LibRaw(0) {} bool fujiw() { return libraw_internal_data.internal_output_params.fuji_width != 0; } int bps() { return libraw_internal_data.unpacker_data.tiff_bps; } bool fixedmax() { libraw_decoder_info_t d; get_decoder_info(&d); return d.decoder_flags & LIBRAW_DECODER_FIXEDMAXC; } int samples() { return libraw_internal_data.unpacker_data.tiff_samples; } };
static Core *R; static std::string S;
static int ax, ay, aw, ah, cx, cy, cw, ch, flipv; static bool whole, ready; // the light-sensitive area and the picture inside it
static std::vector<Gain> gains; static std::vector<Vig> vigs; static Warp warp; static Local loc; static bool useLoc; static float baseEv; static int comp;
static float white = 65535, wbmul[4]; static float M[3][4], P[3][3]; static bool outP3; static vf lut; static const int LN = 8192; static const float XTOP = 8;
struct Pic { int w = 0, h = 0; vf d; }; static Pic prev; static bool prevP3; static int prevW, prevH; static std::vector<u8> big; static int bigW, bigH;
static float facts[8]; static int how; static float apart = 0.5f; // 1: the curve on each colour by itself, as most cameras do; 0: hues stay exactly

static void walk(const Tiff &t, size_t at, int depth, size_t &found) {
  for (int hop = 0; at && at + 2 < FN && hop < 12; hop++) {
    u32 n = t.u(at, 2); if (n > 1000) return; size_t end = at + 2 + n * 12; u32 w = 0, c = 0, ri = 1, ci = 1, sub = 0; 
    for (u32 i = 0; i < n; i++) {
      size_t p = at + 2 + i * 12; u32 tag = t.u(p, 2), type = t.u(p + 2, 2), cnt = t.u(p + 4, 4), v = type == 3 ? t.u(p + 8, 2) : t.u(p + 8, 4); size_t off = t.u(p + 8, 4);
      if (tag == 254) sub = v; else if (tag == 256) w = v; else if (tag == 259) c = v; else if (tag == 50975) ri = v; else if (tag == 52547) ci = v;
      else if (tag == 330 && depth < 3) { for (u32 k = 0; k < cnt && k < 16; k++) walk(t, cnt == 1 ? off : t.u(off + 4 * k, 4), depth + 1, found); }
      else if ((tag == 52525 || tag == 52544) && !loc.V) {
        Local m; m.V = t.u(off, 4); m.H = t.u(off + 4, 4); m.sv = t.d(off + 8); m.sh = t.d(off + 16); m.ov = t.d(off + 24); m.oh = t.d(off + 32); m.N = t.u(off + 40, 4); for (int k = 0; k < 5; k++) m.w[k] = t.f(off + 44 + 4 * k); size_t q = off + 64; u32 dt = 3; float lo = 0, hi = 1;
        if (tag == 52544) { dt = t.u(q, 4); m.gamma = t.f(q + 4); lo = t.f(q + 8); hi = t.f(q + 12); q += 16; } unsigned long long z = (unsigned long long)m.V * m.H * m.N; int bs = dt == 0 ? 1 : dt < 3 ? 2 : 4;
        if (m.V > 0 && m.H > 0 && m.N > 0 && z < 20000000 && q + z * bs <= FN) { m.t.resize(z); for (size_t k = 0; k < z; k++) { float g; if (dt == 0) g = lo + F[q + k] / 255.f * (hi - lo); else if (dt == 1) g = lo + t.u(q + 2 * k, 2) / 65535.f * (hi - lo); else if (dt == 2) { u32 b = t.u(q + 2 * k, 2), e = (b >> 10) & 31, f = b & 1023; g = e ? ldexpf(1 + f / 1024.f, int(e) - 15) : ldexpf(f / 1024.f, -14); if (b >> 15) g = -g; } else g = t.f(q + 4 * k); m.t[k] = g > 0 && g < 1e4f ? g : 1; } loc = m; }
      }
    }
    if (c == 52546 && w > found && !(sub & 1)) { found = w; gRow = std::max(1u, std::min(ri, 8u)); gCol = std::max(1u, std::min(ci, 8u)); }
    at = t.u(end, 4);
  }
}
static void opcodes(const void *d, u32 n, int list) {
  if (!d || n < 4) return; Be b{ (const u8 *)d, n }; u32 cnt = b.u(); for (u32 i = 0; i < cnt && b.at + 16 <= n; i++) {
    u32 id = b.u(); b.u(); b.u(); u32 z = b.u(); size_t next = b.at + z; if (next > n) return; const size_t end = b.n; b.n = next;
    if (id == 9) { Gain g; g.t = b.u(); g.l = b.u(); g.b = b.u(); g.r = b.u(); g.plane = b.u(); g.planes = b.u(); g.rp = b.u(); g.cp = b.u(); g.V = b.u(); g.H = b.u(); g.sv = b.d(); g.sh = b.d(); g.ov = b.d(); g.oh = b.d(); g.P = b.u(); size_t m = size_t(g.V) * g.H * g.P; if (m && m < 4000000 && g.rp && g.cp && b.at + m * 4 <= next) { g.g.resize(m); for (auto &v : g.g) v = b.f(); if (list == 3) { g.rp = g.cp = 1; } gains.push_back(g); } }
    else if (id == 3 && list == 3) { Vig v; for (double &k : v.k) k = b.d(); v.cx = b.d(); v.cy = b.d(); if (b.at <= next) vigs.push_back(v); }
    else if (id == 1 && list == 3 && !warp.n) { Warp w; w.n = b.u(); if (w.n >= 1 && w.n <= 4) { for (int k = 0; k < w.n; k++) for (int j = 0; j < 6; j++) w.k[k][j] = b.d(); w.cx = b.d(); w.cy = b.d(); if (b.at <= next) warp = w; } }
    b.n = end; b.at = next;
  }
}

/* ---------- the picture inside the file ---------- */
struct Err { jpeg_error_mgr m; jmp_buf j; }; static void oops(j_common_ptr c) { longjmp(((Err *)c->err)->j, 1); } static void quiet(j_common_ptr, int) {} static void quiet2(j_common_ptr) {}
static float lin(float v) { return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f); } static float enc(float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1 / 2.4f) - 0.055f; }
static const float XYZ2S[3][3] = { { 3.1341f, -1.6174f, -0.4907f }, { -0.9788f, 1.9161f, 0.0335f }, { 0.0719f, -0.2290f, 1.4052f } }; // from the D50 values that profiles hold
static const float S2P[3][3] = { { 0.8225f, 0.1775f, 0 }, { 0.0332f, 0.9668f, 0 }, { 0.0171f, 0.0724f, 0.9105f } }, P2S[3][3] = { { 1.2249f, -0.2249f, 0 }, { -0.0420f, 1.0420f, 0 }, { -0.0196f, -0.0786f, 1.0983f } }, A2S[3][3] = { { 1.3984f, -0.3984f, 0 }, { 0, 1, 0 }, { 0, -0.0429f, 1.0429f } };
static bool profile(const u8 *d, u32 n, float m[3][3]) { // colours of a profile made of three primaries
  if (n < 132) return false; auto r = [&](u32 p) { return p + 4 <= n ? u32(d[p] << 24 | d[p + 1] << 16 | d[p + 2] << 8 | d[p + 3]) : 0u; }; float x[3][3]; int got = 0; const char *k[3] = { "rXYZ", "gXYZ", "bXYZ" };
  for (u32 i = 0, c = std::min(r(128), 60u); i < c; i++) for (int j = 0; j < 3; j++) if (132 + i * 12 + 12 <= n && !memcmp(d + 132 + i * 12, k[j], 4)) { u32 o = r(136 + i * 12); for (int q = 0; q < 3; q++) x[q][j] = int(r(o + 8 + 4 * q)) / 65536.f; got |= 1 << j; }
  if (got != 7) return false; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { m[i][j] = 0; for (int q = 0; q < 3; q++) m[i][j] += XYZ2S[i][q] * x[q][j]; } return true;
}
static bool jpeg_small(const u8 *d, size_t n, Pic &o, int side, bool adobe) {
  jpeg_decompress_struct c; Err e; c.err = jpeg_std_error(&e.m); e.m.error_exit = oops; e.m.emit_message = quiet; e.m.output_message = quiet2; std::vector<u8> *row = new std::vector<u8>; JOCTET *icc = nullptr; unsigned in = 0;
  if (setjmp(e.j)) { jpeg_destroy_decompress(&c); delete row; return false; } jpeg_create_decompress(&c); jpeg_save_markers(&c, JPEG_APP0 + 2, 0xffff); jpeg_mem_src(&c, d, n); jpeg_read_header(&c, TRUE); if (c.num_components != 3 && c.num_components != 1) longjmp(e.j, 1);
  prevW = c.image_width; prevH = c.image_height; float m[3][3]; bool has = jpeg_read_icc_profile(&c, &icc, &in) && profile(icc, in, m); free(icc); if (!has && adobe) { memcpy(m, A2S, sizeof m); has = true; } prevP3 = has && m[0][0] > 1.18f && m[0][0] < 1.27f; if (has && fabsf(m[0][0] - 1) < 0.02f) has = false;
  c.out_color_space = JCS_RGB; c.scale_num = 8; c.scale_denom = 8; int k = std::max(prevW, prevH) / side; c.scale_num = k >= 8 ? 1 : k >= 4 ? 2 : k >= 2 ? 4 : 8; jpeg_start_decompress(&c); o.w = c.output_width; o.h = c.output_height; o.d.assign(size_t(o.w) * o.h * 3, 0); row->resize(o.w * 3); float tab[256]; for (int i = 0; i < 256; i++) tab[i] = lin(i / 255.f);
  while (c.output_scanline < c.output_height) { float *t = &o.d[size_t(c.output_scanline) * o.w * 3]; u8 *r = row->data(); jpeg_read_scanlines(&c, &r, 1); for (int x = 0; x < o.w; x++, r += 3, t += 3) { float a[3] = { tab[r[0]], tab[r[1]], tab[r[2]] }; for (int i = 0; i < 3; i++) t[i] = has ? m[i][0] * a[0] + m[i][1] * a[1] + m[i][2] * a[2] : a[i]; } }
  jpeg_finish_decompress(&c); jpeg_destroy_decompress(&c); delete row; return true;
}
static void preview() {
  auto &L = R->imgdata.thumbs_list; std::vector<int> o; for (int i = 0; i < L.thumbcount; i++) o.push_back(i); std::sort(o.begin(), o.end(), [&](int a, int b) { return (long long)L.thumblist[a].twidth * L.thumblist[a].theight > (long long)L.thumblist[b].twidth * L.thumblist[b].theight; });
  const bool adobe = R->imgdata.color.ExifColorSpace == LIBRAW_COLORSPACE_AdobeRGB || R->imgdata.color.dng_levels.preview_colorspace == 3;
  for (int tries = 0, i = -1; tries <= (int)o.size() && tries < 6; tries++) {
    i = tries < (int)o.size() ? o[tries] : -1; int e = i < 0 ? R->unpack_thumb() : R->unpack_thumb_ex(i); auto &T = R->imgdata.thumbnail; if (e || !T.thumb || !T.tlength) continue; const u8 *d = (const u8 *)T.thumb; Pic p; bool ok = false;
    if (T.tformat == LIBRAW_THUMBNAIL_JPEG) { ok = jpeg_small(d, T.tlength, p, 700, adobe); if (ok && big.empty()) { big.assign(d, d + T.tlength); bigW = prevW; bigH = prevH; } }
    else if (T.tformat == LIBRAW_THUMBNAIL_JPEGXL) { u32 w = 0, h = 0; int bits; bool fl; if (jxl_read(d, T.tlength, p.d, w, h, 3, bits, fl)) { p.w = prevW = w; p.h = prevH = h; for (auto &v : p.d) v = lin(std::max(0.f, v)); ok = true; } }
    else if (T.tformat == LIBRAW_THUMBNAIL_BITMAP && T.tcolors == 3 && (size_t)T.twidth * T.theight * 3 <= T.tlength) { p.w = prevW = T.twidth; p.h = prevH = T.theight; p.d.resize(size_t(p.w) * p.h * 3); for (size_t q = 0; q < p.d.size(); q++) p.d[q] = lin(d[q] / 255.f); ok = true; }
    if (ok && p.w >= 100 && p.h >= 60) { prev = std::move(p); return; }
  }
}

/* ---------- opening ---------- */
API int raw_open(u8 *d, size_t n) {
  F = d; FN = n; delete R; R = new Core; gains.clear(); vigs.clear(); warp = Warp(); loc = Local(); prev = Pic(); prevP3 = false; big.clear(); gRow = gCol = 1; ready = false; how = 0; comp = 0; baseEv = 0;
  R->imgdata.rawparams.max_raw_memory_mb = 2000; R->imgdata.rawparams.options |= LIBRAW_RAWOPTIONS_ALLOW_JPEGXL_PREVIEWS; int e = R->open_buffer(d, n); if (e) return e; auto &I = R->imgdata; auto &Z = I.sizes;
  if (n > 8 && (!memcmp(d, "II", 2) || !memcmp(d, "MM", 2)) && I.idata.dng_version) { Tiff t{ d[0] == 'I' }; size_t found = 0; walk(t, t.u(4, 4), 0, found); auto &o = I.color.dng_levels.rawopcodes; opcodes(o[1].data, o[1].len, 2); opcodes(o[2].data, o[2].len, 3); baseEv = I.color.dng_levels.baseline_exposure; if (!(baseEv > -8 && baseEv < 8)) baseEv = 0; }
  if (!I.idata.raw_count || !Z.width || !Z.height) return LIBRAW_FILE_UNSUPPORTED;
  ax = Z.left_margin; ay = Z.top_margin; aw = Z.width; ah = Z.height; flipv = Z.flip & 7; whole = R->fujiw() || I.idata.is_foveon || fabs(Z.pixel_aspect - 1) > 0.002; cx = cy = 0; cw = aw; ch = ah;
  auto &c = Z.raw_inset_crops[0]; // the size that the camera itself gives its pictures; LibRaw may have rounded the area to the pattern of the colour filter, so widen it back in whole patterns
  if (!whole && c.cleft < 0xffff && c.ctop < 0xffff && c.cwidth > aw * 0.8 && c.cheight > ah * 0.8 && c.cleft + c.cwidth <= Z.raw_width && c.ctop + c.cheight <= Z.raw_height) {
    const int s = I.idata.filters == LIBRAW_XTRANS ? 6 : 2, x1 = std::max(ax + aw, c.cleft + c.cwidth), y1 = std::max(ay + ah, c.ctop + c.cheight); while (c.cleft < ax && ax >= s) ax -= s; while (c.ctop < ay && ay >= s) ay -= s;
    if (c.cleft >= ax && c.ctop >= ay) { aw = x1 - ax; ah = y1 - ay; Z.left_margin = ax; Z.top_margin = ay; Z.width = Z.iwidth = aw; Z.height = Z.iheight = ah; cx = c.cleft - ax; cy = c.ctop - ay; cw = c.cwidth; ch = c.cheight; } else { ax = Z.left_margin; ay = Z.top_margin; }
  }
  return 0;
}
static std::string js(const char *s) { std::string o; for (; *s; s++) { if (*s == '"' || *s == '\\') o += '\\'; if ((u8)*s >= 32 && (u8)*s < 127) o += *s; } return o; }
API const char *raw_info() {
  auto &I = R->imgdata; auto &g = I.other.parsed_gps; char b[1600]; const bool side = flipv & 4;
  snprintf(b, sizeof b, "{\"make\":\"%s\",\"model\":\"%s\",\"w\":%d,\"h\":%d,\"flip\":%d,\"filters\":%u,\"colors\":%d,\"dng\":%d,\"time\":%lld,\"iso\":%g,\"shutter\":%g,\"aperture\":%g,\"focal\":%g,\"lens\":\"%s\",\"gps\":%d,\"lat\":[%g,%g,%g],\"lon\":[%g,%g,%g],\"latref\":\"%c\",\"lonref\":\"%c\",\"decoder\":\"%s\",\"ev\":%g,\"gains\":%d,\"warp\":%d,\"local\":%d,\"prev\":[%d,%d],\"big\":[%d,%d],\"p3\":%d}",
    js(I.idata.make).c_str(), js(I.idata.model).c_str(), side ? ch : cw, side ? cw : ch, flipv, I.idata.filters, I.idata.colors, I.idata.dng_version ? 1 : 0, (long long)I.other.timestamp, I.other.iso_speed, I.other.shutter, I.other.aperture, I.other.focal_len, js(I.lens.Lens).c_str(), g.gpsparsed ? 1 : 0, g.latitude[0], g.latitude[1], g.latitude[2], g.longitude[0], g.longitude[1], g.longitude[2],
    g.latref > 32 ? g.latref : 'N', g.longref > 32 ? g.longref : 'E', [] { static libraw_decoder_info_t d; R->get_decoder_info(&d); return d.decoder_name ? d.decoder_name : ""; }(), baseEv, (int)gains.size(), warp.n, loc.V, prevW, prevH, bigW, bigH, prevP3); S = b; return S.c_str();
}
API void raw_preview() {
  prevW = prevH = bigW = bigH = 0; preview(); const bool lies = (aw > ah) == (bigW > bigH); const int w = lies ? bigW : bigH, h = lies ? bigH : bigW; // a full size JPEG inside tells how large the camera makes its pictures
  if (!whole && cw == aw && ch == ah && w <= aw && h <= ah && w > aw * 0.97 && h > ah * 0.97 && w % 2 == 0 && h % 2 == 0) { cx = (aw - w) / 4 * 2; cy = (ah - h) / 4 * 2; cw = w; ch = h; }
}
API const u8 *raw_big() { return big.data(); } API size_t raw_bign() { return big.size(); }

/* ---------- developing a piece, in the coordinates of the light-sensitive area ---------- */
struct Piece { const u16(*d)[4]; int w, h, x, y; };
static int step() { return R->imgdata.rawdata.iparams.filters == LIBRAW_XTRANS ? 6 : 2; }
static int develop(int x, int y, int w, int h, bool rough, Piece &o) {
  auto &O = R->imgdata.params; const int s = step(), pad = rough ? 0 : 24; int x0 = std::max(0, x - pad) / s * s, y0 = std::max(0, y - pad) / s * s, x1 = std::min(aw, x + w + pad), y1 = std::min(ah, y + h + pad);
  if (s == 6 && !rough) { y1 = std::min(ah, std::max(y1, y0 + 540)); y0 = std::max(0, std::min(y0, y1 - 540)) / s * s; x1 = std::min(aw, std::max(x1, x0 + 540)); x0 = std::max(0, std::min(x0, x1 - 540)) / s * s; } // LibRaw takes no smaller piece of this pattern
  if (whole) { O.cropbox[0] = O.cropbox[1] = 0; O.cropbox[2] = O.cropbox[3] = ~0u; x0 = y0 = 0; } else { O.cropbox[0] = x0; O.cropbox[1] = y0; O.cropbox[2] = x1 - x0; O.cropbox[3] = y1 - y0; }
  O.no_interpolation = rough; O.highlight = rough ? 1 : 2; O.use_camera_wb = 0; O.use_auto_wb = 0; for (int i = 0; i < 4; i++) O.user_mul[i] = wbmul[i]; O.output_color = 0; O.output_bps = 16; O.gamm[0] = O.gamm[1] = 1; O.no_auto_bright = 1; O.adjust_maximum_thr = 0; O.user_flip = 0; O.use_fuji_rotate = 1; O.user_qual = s == 6 ? 2 : -1; /* one pass for X-Trans: three take twice as long and look the same */
  int e = R->dcraw_process(); if (e) return e; if (!R->imgdata.image) return -1; o = { R->imgdata.image, R->imgdata.sizes.width, R->imgdata.sizes.height, x0, y0 }; return 0;
}
static float bil(const vf &t, int V, int H, int P, int p, double v, double h) { v = std::min(std::max(v, 0.0), V - 1.0); h = std::min(std::max(h, 0.0), H - 1.0); int a = std::min(int(v), std::max(0, V - 2)), b = std::min(int(h), std::max(0, H - 2)), a1 = std::min(a + 1, V - 1), b1 = std::min(b + 1, H - 1); float fv = v - a, fh = h - b; auto g = [&](int i, int j) { return t[(size_t(i) * H + j) * P + p]; }; return (g(a, b) * (1 - fh) + g(a, b1) * fh) * (1 - fv) + (g(a1, b) * (1 - fh) + g(a1, b1) * fh) * fv; }
// brightness of each colour at a place, from the maps that the phone stored
static void shade(double x, double y, float *g) {
  g[0] = g[1] = g[2] = 1; if (gains.empty() && vigs.empty()) return; float s[3] = { 1, 1, 1 }; float gg = 0; int gn = 0; bool cfa = false;
  for (auto &m : gains) { const double v = ((y + 0.5) / ah - m.ov) / (m.sv > 0 ? m.sv : 1), h = ((x + 0.5) / aw - m.oh) / (m.sh > 0 ? m.sh : 1);
    if (R->imgdata.rawdata.iparams.filters && (m.rp > 1 || m.cp > 1)) { int c = R->COLOR(m.t % 6, m.l % 6); float k = bil(m.g, m.V, m.H, m.P, 0, v, h); cfa = true; if (c == 1 || c == 3) { gg += k; gn++; } else if (c < 3) s[c] *= k; }
    else for (int c = 0; c < 3; c++) if (c >= (int)m.plane && c < int(m.plane + m.planes) || R->imgdata.rawdata.iparams.filters) s[c] *= bil(m.g, m.V, m.H, m.P, std::min<int>(std::max(0, c - (int)m.plane), m.P - 1), v, h); }
  if (cfa && gn) s[1] *= gg / gn; for (auto &q : vigs) { double X = q.cx * aw, Y = q.cy * ah, m = 0; for (int i = 0; i < 4; i++) m = std::max(m, hypot((i & 1 ? aw : 0) - X, (i & 2 ? ah : 0) - Y)); double r = ((x - X) * (x - X) + (y - Y) * (y - Y)) / (m * m), k = 1 + r * (q.k[0] + r * (q.k[1] + r * (q.k[2] + r * (q.k[3] + r * q.k[4])))); for (float &v : s) v *= k; }
  for (int c = 0; c < 3; c++) g[c] = s[c];
}
static const float S2RIMM[3][3] = { { 0.5293f, 0.3301f, 0.1406f }, { 0.0983f, 0.8735f, 0.0282f }, { 0.0169f, 0.1177f, 0.8654f } };
static float local(double x, double y, const float *s) { // s: linear sRGB
  float p[3]; for (int i = 0; i < 3; i++) p[i] = std::max(0.f, S2RIMM[i][0] * s[0] + S2RIMM[i][1] * s[1] + S2RIMM[i][2] * s[2]); float v = loc.w[0] * p[0] + loc.w[1] * p[1] + loc.w[2] * p[2] + loc.w[3] * std::min(p[0], std::min(p[1], p[2])) + loc.w[4] * std::max(p[0], std::max(p[1], p[2]));
  v = std::min(1.f, std::max(0.f, v * exp2f(baseEv))); if (loc.gamma != 1) v = powf(v, loc.gamma); v *= loc.N; int i = std::min(int(v), loc.N - 1), j = std::min(i + 1, loc.N - 1); float f = v - i; const double a = ((y + 0.5) / ah - loc.ov) / (loc.sv > 0 ? loc.sv : 1), b = ((x + 0.5) / aw - loc.oh) / (loc.sh > 0 ? loc.sh : 1); return bil(loc.t, loc.V, loc.H, loc.N, i, a, b) * (1 - f) + bil(loc.t, loc.V, loc.H, loc.N, j, a, b) * f;
}

API int raw_unpack() {
  int e = R->unpack(); if (e) return e; auto &I = R->imgdata; auto &C = I.color; for (int i = 0; i < 4; i++) wbmul[i] = C.cam_mul[i]; if (C.as_shot_wb_applied) wbmul[0] = wbmul[1] = wbmul[2] = wbmul[3] = 1; else if (!(wbmul[0] > 0.00001f && wbmul[2] > 0.00001f)) for (int i = 0; i < 4; i++) wbmul[i] = C.pre_mul[i]; if (!(wbmul[0] > 0) || !(wbmul[2] > 0)) wbmul[0] = wbmul[1] = wbmul[2] = wbmul[3] = 1;
  if (!(wbmul[1] > 0)) wbmul[1] = 1; if (!(wbmul[3] > 0)) wbmul[3] = wbmul[1]; if (I.idata.colors < 4) wbmul[3] = wbmul[1]; if (I.idata.colors == 1) wbmul[0] = wbmul[2] = wbmul[3] = wbmul[1]; float lo = 1e9, hi = 0; for (float v : wbmul) { lo = std::min(lo, v); hi = std::max(hi, v); } white = 65535.f * lo / hi; return 0;
}
API void raw_forget() { R->recycle_datastream(); F = nullptr; FN = 0; } // the file itself is no longer needed

/* ---------- fitting the look ---------- */
static float curve(float x) { if (!(x > 0)) return 0; float u = sqrtf(std::min(x, XTOP) / XTOP) * (LN - 1); int i = std::min(int(u), LN - 2); return lut[i] + (lut[i + 1] - lut[i]) * (u - i); }
static void tone(const float *a, float *o) { // the curve on the highest and the lowest colour, the third one in between, so hues stay
  int h = a[0] >= a[1] ? (a[0] >= a[2] ? 0 : 2) : (a[1] >= a[2] ? 1 : 2), l = a[0] < a[1] ? (a[0] < a[2] ? 0 : 2) : (a[1] < a[2] ? 1 : 2); if (h == l) { o[0] = o[1] = o[2] = curve(a[0]); return; } int m = 3 - h - l; float H = curve(a[h]), L = curve(a[l]); o[h] = H; o[l] = L; float lo = std::max(0.f, a[l]), d = a[h] - lo; o[m] = d > 1e-7f ? L + (H - L) * std::max(0.f, a[m] - lo) / d : H; if (apart > 0) o[m] += (curve(a[m]) - o[m]) * apart;
}
struct Fit { float corr, err, apart, d[3][2], g[3]; vf lut; bool usable; };
static void smooth(vf &y, int n) { vf t(y); for (int k = 0; k < n; k++) { for (size_t i = 1; i + 1 < y.size(); i++) t[i] = (y[i - 1] + 2 * y[i] + y[i + 1]) / 4; y = t; } }
// knots: the curve as output (0..1, as stored in a file) over sqrt-spaced input
static void setLut(const vf &x, const vf &y, vf &o) { o.resize(LN); size_t k = 0; const size_t n = x.size(); for (int i = 0; i < LN; i++) { float u = i / float(LN - 1) * sqrtf(XTOP); while (k + 2 < n && u > x[k + 1]) k++; float d = x[k + 1] - x[k], s = d > 0 ? (y[k + 1] - y[k]) / d : 0; if (u > x[n - 1]) s = std::max(s, 0.25f); o[i] = std::min(1.f, std::max(0.f, u > x[n - 1] ? y[n - 1] + s * (u - x[n - 1]) : y[k] + s * (u - x[k]))); if (i && o[i] < o[i - 1]) o[i] = o[i - 1]; } }
static void plain(const std::vector<float> &a, size_t n, vf &o) { // no usable picture inside: a calm standard look
  vf m(n); for (size_t i = 0; i < n; i++) m[i] = std::max(a[i * 3], std::max(a[i * 3 + 1], a[i * 3 + 2])); std::sort(m.begin(), m.end()); float top = n ? m[size_t(n * 0.985)] : 1, g = std::min(exp2f(0.6f + std::max(-1.f, std::min(3.f, baseEv))), std::max(1.f, 0.85f / std::max(top, 0.02f)));
  o.resize(LN); for (int i = 0; i < LN; i++) { float u = i / float(LN - 1), x = u * u * XTOP * g; float c = x < 0.6f ? x : 0.6f + 0.4f * (1 - expf(-(x - 0.6f) / 0.4f)); float s = enc(c); o[i] = std::min(1.f, s + 0.45f * (s * s * (3 - 2 * s) - s)); }
}
static Fit fit(vf a, const vf &p, size_t n, bool wb) { // a: ours, p: the camera's; both linear sRGB on the same grid
  Fit f; memset(f.d, 0, sizeof f.d); f.g[0] = f.g[1] = f.g[2] = 1; f.usable = false; f.corr = 0; f.err = 9; if (n < 400) return f; vf b(a), xs(n), ys(n); const int K = 160; vf kx(K + 1), ky(K + 1), fy;
  double sat = 0, lum = 0; for (size_t i = 0; i < n; i++) { const float *q = &p[i * 3]; float h = std::max(q[0], std::max(q[1], q[2])), l = std::min(q[0], std::min(q[1], q[2])); sat += h - l; lum += h; } const bool grey = sat < 0.02 * lum;
  for (int it = 0; it < 6; it++) {
    for (size_t i = 0; i < n; i++) { const float *q = &b[i * 3], *r = &p[i * 3]; xs[i] = sqrtf(std::max(0.f, grey ? 0.2126f * q[0] + 0.7152f * q[1] + 0.0722f * q[2] : std::max(q[0], std::max(q[1], q[2])))); ys[i] = enc(std::min(1.f, std::max(0.f, std::max(r[0], std::max(r[1], r[2]))))); } fy = ys; vf sx(xs), sy(ys); std::sort(sx.begin(), sx.end()); std::sort(sy.begin(), sy.end());
    kx[0] = ky[0] = 0; for (int k = 1; k <= K; k++) { size_t i0 = size_t(double(k - 1) / K * (n - 1)), i1 = size_t(double(k) / K * (n - 1)); double X = 0, Y = 0; for (size_t i = i0; i <= i1; i++) { X += sx[i]; Y += sy[i]; } kx[k] = X / (i1 - i0 + 1); ky[k] = Y / (i1 - i0 + 1); }
    { vf ux, uy; ux.push_back(0); uy.push_back(0); for (int k = 1; k <= K; k++) if (kx[k] > ux.back() + 0.004f) { ux.push_back(kx[k]); uy.push_back(std::max(ky[k], uy.back())); } if (ux.size() < 6) return f; if (ux.size() > 1 && uy[1] / ux[1] > 2.2f * (uy[2] / ux[2])) uy[1] = ux[1] * uy[2] / ux[2]; vf w(uy); smooth(w, 3); w[0] = 0; setLut(ux, w, f.lut); }
    if (grey || it == 5) break; lut = f.lut; // colours: what is left between ours and theirs once the curve is taken out
    vf inv(1025); { int j = 0; for (int i = 0; i <= 1024; i++) { while (j < LN - 1 && lut[j] < i / 1024.f) j++; float u = j / float(LN - 1); inv[i] = u * u * XTOP; } } double A[3][3][3] = {}; const float cap = inv[1000];
    if (wb && it < 3) { // what the camera shows as grey tells the white balance, should the file not say it in a way that LibRaw reads
      double u[3] = {}, v[3] = {}; size_t k = 0; for (size_t i = 0; i < n; i++) { const float *q = &a[i * 3], *r = &p[i * 3]; float e[3], hi = 0, lo = 9; for (int c = 0; c < 3; c++) { e[c] = enc(std::max(0.f, r[c])); hi = std::max(hi, e[c]); lo = std::min(lo, e[c]); } if (hi > 0.92f || lo < 0.12f || hi - lo > 0.07f * hi || q[0] <= 0 || q[1] <= 0 || q[2] <= 0) continue; k++; for (int c = 0; c < 3; c++) { float t = std::min(cap, inv[std::min(1024, int(e[c] * 1024))]), w = 1 / (q[1] * q[1]); u[c] += w * q[c] * t; v[c] += w * q[c] * q[c]; } }
      if (k > n / 50) { float z = u[1] / v[1]; for (int c = 0; c < 3; c++) { float m = std::min(2.f, std::max(0.5f, float(u[c] / v[c]) / z)); f.g[c] *= m; for (size_t i = 0; i < n; i++) a[i * 3 + c] *= m; } b = a; continue; }
    }
    for (size_t i = 0; i < n; i++) { const float *q = &a[i * 3], *r = &p[i * 3]; float hi = std::max(r[0], std::max(r[1], r[2])), qh = std::max(q[0], std::max(q[1], q[2])); if (hi > 0.93f || hi < 0.004f || qh > 0.95f || qh <= 0) continue; float u1 = q[0] - q[1], u2 = q[2] - q[1], w = 1 / ((qh + 0.01f) * (qh + 0.01f)); for (int c = 0; c < 3; c++) { float e = enc(std::max(0.f, r[c])) * 1024; int k = std::min(1023, int(e)); float t = std::min(cap, inv[k] + (inv[k + 1] - inv[k]) * (e - k)) - q[c]; if (fabsf(t) > 0.6f * qh) continue; A[c][0][0] += w * u1 * u1; A[c][0][1] += w * u1 * u2; A[c][1][1] += w * u2 * u2; A[c][0][2] += w * u1 * t; A[c][1][2] += w * u2 * t; } }
    for (int c = 0; c < 3; c++) { double r = n * 0.004, a0 = A[c][0][0] + r, a1 = A[c][0][1], a2 = A[c][1][1] + r, det = a0 * a2 - a1 * a1; f.d[c][0] = std::min(0.5, std::max(-0.5, (A[c][0][2] * a2 - A[c][1][2] * a1) / det)); f.d[c][1] = std::min(0.5, std::max(-0.5, (A[c][1][2] * a0 - A[c][0][2] * a1) / det)); }
    for (size_t i = 0; i < n; i++) { const float *q = &a[i * 3]; float u1 = q[0] - q[1], u2 = q[2] - q[1]; for (int c = 0; c < 3; c++) b[i * 3 + c] = q[c] + f.d[c][0] * u1 + f.d[c][1] * u2; }
  }
  lut = f.lut; for (int way = 0; way < 3; way++) {
    apart = way / 2.f; double sx = 0, sy = 0, xx = 0, yy = 0, xy = 0, e = 0; for (size_t i = 0; i < n; i++) { float o[3]; tone(&b[i * 3], o); double x = 0, y = 0; for (int c = 0; c < 3; c++) { float r = enc(std::min(1.f, std::max(0.f, p[i * 3 + c]))); x += o[c]; y += r; e += (o[c] - r) * (o[c] - r); } sx += x; sy += y; xx += x * x; yy += y * y; xy += x * y; }
    double vx = xx - sx * sx / n, vy = yy - sy * sy / n; e = sqrt(e / n / 3); if (e < f.err) { f.err = e; f.apart = apart; f.corr = vx > 0 && vy > 0 ? (xy - sx * sy / n) / sqrt(vx * vy) : 0; }
  }
  f.usable = true; return f;
}
static void area(const Pic &s, double x0, double y0, double w, double h, int gw, int gh, vf &o) { // averages, with the exact share of each pixel at the edges
  o.assign(size_t(gw) * gh * 3, 0); for (int y = 0; y < gh; y++) { const double a = std::max(0.0, y0 + y * h / gh), b = std::min<double>(s.h, y0 + (y + 1) * h / gh); for (int x = 0; x < gw; x++) { const double l = std::max(0.0, x0 + x * w / gw), r = std::min<double>(s.w, x0 + (x + 1) * w / gw); double t[3] = { 0, 0, 0 }, n = 0; for (int i = int(a); i < b && i < s.h; i++) { const double v = std::min(b, i + 1.0) - std::max(a, double(i)); for (int j = int(l); j < r && j < s.w; j++) { const double k = v * (std::min(r, j + 1.0) - std::max(l, double(j))); n += k; for (int c = 0; c < 3; c++) t[c] += k * s.d[(size_t(i) * s.w + j) * 3 + c]; } } if (n > 0) for (int c = 0; c < 3; c++) o[(size_t(y) * gw + x) * 3 + c] = t[c] / n; } } }

// straightening that a phone's file asks for: where a pixel of the finished picture comes from
static double WX, WY, WM; static bool warpInit() { if (!warp.n || whole) return false; WM = 1; WX = warp.cx * (aw - 1); WY = warp.cy * (ah - 1); for (int i = 0; i < 4; i++) WM = std::max(WM, hypot((i & 1 ? aw - 1 : 0) - WX, (i & 2 ? ah - 1 : 0) - WY)); return true; }
static void from(int p, double px, double py, double &ox, double &oy) { const double *k = warp.k[std::min(p, warp.n - 1)], dx = (px - WX) / WM, dy = (py - WY) / WM, r = dx * dx + dy * dy, f = k[0] + r * (k[1] + r * (k[2] + r * k[3])); ox = WX + WM * (dx * f + k[4] * 2 * dx * dy + k[5] * (r + 2 * dx * dx)); oy = WY + WM * (dy * f + k[5] * 2 * dx * dy + k[4] * (r + 2 * dy * dy)); }

API int raw_fit(int canP3) {
  auto &I = R->imgdata; const int s = step(), cell = std::max(s, (std::max(cw, ch) / 640 + s - 1) / s * s); const int gw = std::max(1, (cw + cx % s + cell - 1) / cell), gh = std::max(1, (ch + cy % s + cell - 1) / cell); Pic g; g.w = gw; g.h = gh; g.d.assign(size_t(gw) * gh * 3, 0); std::vector<float> n(size_t(gw) * gh * 3, 0); const int ox = cx / s * s, oy = cy / s * s; double top = 0; int dmax = 0; const int band = std::max(1, 512 / cell) * cell;
  I.params.user_sat = 0; const float keep = white;
  if (!whole) for (int y = 0; y < gh * cell; y += band) {
    const int hh = std::min(band, gh * cell - y); Piece p; int e = develop(ox, oy + y, gw * cell, hh, true, p); if (e) return e; dmax = std::max(dmax, (int)I.color.data_maximum); top = std::max(top, (double)I.color.maximum); const bool f = I.idata.filters != 0; const int cols = I.idata.colors;
    for (int r = 0; r < std::min(hh, p.h); r++) for (int c = 0; c < std::min(gw * cell, p.w); c++) { size_t q = (size_t((y + r) / cell) * gw + c / cell) * 3; const u16 *v = p.d[size_t(r) * p.w + c]; if (f) { int k = R->COLOR(r, c); if (k == 3 && cols == 3) k = 1; if (k < 3) { g.d[q + k] += v[k]; n[q + k]++; } } else for (int k = 0; k < 3; k++) { g.d[q + k] += v[cols == 1 ? 0 : k]; n[q + k]++; } }
  } else { Piece p; int e = develop(0, 0, aw, ah, false, p); if (e) return e; cw = p.w; ch = p.h; g.w = std::max(1, cw / cell); g.h = std::max(1, ch / cell); g.d.assign(size_t(g.w) * g.h * 3, 0); n.assign(g.d.size(), 0); for (int r = 0; r < g.h * cell; r++) for (int c = 0; c < g.w * cell; c++) { size_t q = (size_t(r / cell) * g.w + c / cell) * 3; const u16 *v = p.d[size_t(r) * p.w + c]; for (int k = 0; k < 3; k++) { g.d[q + k] += v[k]; n[q + k]++; } } }
  float scale = 1; if (!whole && dmax > 0 && top > 0 && !R->fixedmax() && dmax < top && dmax > top * 0.75) { I.params.user_sat = dmax; scale = top / dmax; } else if (!whole && top > 0) I.params.user_sat = int(top); // the sensor's real ceiling, the same for every piece
  // camera colours to linear sRGB
  const int cols = I.idata.colors; for (int i = 0; i < 3; i++) for (int c = 0; c < 4; c++) M[i][c] = c < cols ? I.color.rgb_cam[i][c] : 0; if (cols == 1) for (int i = 0; i < 3; i++) { M[i][0] = 1; M[i][1] = M[i][2] = M[i][3] = 0; }
  for (int i = 0; i < 3; i++) { float t = 0; for (int c = 0; c < 4; c++) t += M[i][c]; if (!(fabsf(t) > 0.05f)) { memset(M, 0, sizeof M); M[0][0] = M[1][1] = M[2][2] = 1; break; } }
  vf a(g.d.size()); for (int y = 0; y < g.h; y++) for (int x = 0; x < g.w; x++) { size_t q = (size_t(y) * g.w + x) * 3; float k[3], c[3]; const double px = ox + (x + 0.5) * cell, py = oy + (y + 0.5) * cell; if (whole) k[0] = k[1] = k[2] = 1; else shade(px, py, k); for (int i = 0; i < 3; i++) c[i] = n[q + i] ? std::min(1.f, g.d[q + i] / n[q + i] / keep * scale) * k[i] : 0; for (int i = 0; i < 3; i++) a[q + i] = M[i][0] * c[0] + M[i][1] * c[1] + M[i][2] * c[2]; if (cols == 1) a[q] = a[q + 1] = a[q + 2] = c[0]; }
  if (warpInit()) { vf t(a); for (int y = 0; y < g.h; y++) for (int x = 0; x < g.w; x++) { double u, v; from(1, ox + (x + 0.5) * cell, oy + (y + 0.5) * cell, u, v); for (int c = 0; c < 3; c++) t[(size_t(y) * g.w + x) * 3 + c] = bil(a, g.h, g.w, 3, c, (v - oy) / cell - 0.5, (u - ox) / cell - 0.5); } a = t; }
  Fit best; best.corr = 0; best.err = 9; best.usable = false; useLoc = false; how = 0; g.d = a;
  if (prev.w && cols > 0) {
    if ((prev.w > prev.h) != (g.w > g.h) && (flipv & 4)) { Pic t; t.w = prev.h; t.h = prev.w; t.d.resize(prev.d.size()); for (int y = 0; y < t.h; y++) for (int x = 0; x < t.w; x++) { const int X = flipv & 2 ? t.h - 1 - y : y, Y = flipv & 1 ? t.w - 1 - x : x; const float *q = &prev.d[(size_t(Y) * prev.w + X) * 3]; for (int c = 0; c < 3; c++) t.d[(size_t(y) * t.w + x) * 3 + c] = q[c]; } prev = t; }
    const double A = double(cw) / ch, B = double(prev.w) / prev.h;
    for (int way = 0; way < 2; way++) { // the camera may have cut the picture to another shape, or put bars around a small one
      double gx = double(cx - ox) / cell, gy = double(cy - oy) / cell, gW = std::min(double(cw) / cell, g.w - gx), gH = std::min(double(ch) / cell, g.h - gy), qx = 0, qy = 0, qW = prev.w, qH = prev.h; if (fabs(A / B - 1) > 0.012) { if (!way) { if (A > B) { const double z = gH * B; gx += (gW - z) / 2; gW = z; } else { const double z = gW / B; gy += (gH - z) / 2; gH = z; } } else { if (A > B) { qH = prev.w / A; qy = (prev.h - qH) / 2; } else { qW = prev.h * A; qx = (prev.w - qW) / 2; } } } else if (way) break;
      const int m = std::min(320.0, std::min(gW, qW)), k = std::max(8, int(m * gH / gW)); vf pa, pp; area(g, gx, gy, gW, gH, m, k, pa); area(prev, qx, qy, qW, qH, m, k, pp);
      for (int l = 0; l < (loc.V ? 2 : 1); l++) { vf t(pa); if (l) for (int y = 0; y < k; y++) for (int x = 0; x < m; x++) { float *q = &t[(size_t(y) * m + x) * 3]; float z = local(ox + (gx + (x + 0.5) * gW / m) * cell, oy + (gy + (y + 0.5) * gH / k) * cell, q); for (int c = 0; c < 3; c++) q[c] *= z; } Fit f = fit(t, pp, size_t(m) * k, false); if (f.usable && f.err > 0.03f) { Fit h = fit(t, pp, size_t(m) * k, true); if (h.usable && h.err < f.err * 0.85f) f = h; } facts[way * 2 + l] = f.err; if (f.usable && f.corr > 0.55f && f.err < best.err) { best = f; useLoc = l; } }
    }
  }
  float D[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
  if (best.usable && best.corr > 0.55f) { lut = best.lut; apart = best.apart; how = 1; if (best.corr > 0.85f) { how = 2; for (int c = 0; c < 3; c++) { D[c][0] += best.d[c][0]; D[c][2] += best.d[c][1]; D[c][1] -= best.d[c][0] + best.d[c][1]; for (int k = 0; k < 3; k++) D[c][k] *= best.g[k]; } } } else { plain(a, a.size() / 3, lut); apart = 0.5f; }
  outP3 = canP3 && prevP3; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { P[i][j] = 0; for (int q = 0; q < 3; q++) P[i][j] += (outP3 ? S2P[i][q] : i == q) * D[q][j]; } facts[4] = best.corr; facts[5] = best.err; facts[6] = scale; ready = true; return 0;
}
API const char *raw_look() { char b[600]; const bool side = flipv & 4; snprintf(b, sizeof b, "{\"w\":%d,\"h\":%d,\"p3\":%d,\"how\":%d,\"local\":%d,\"corr\":%.4f,\"err\":%.4f,\"scale\":%.4f,\"m\":[%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f],\"mid\":%.3f,\"apart\":%.1f}", side ? ch : cw, side ? cw : ch, outP3, how, useLoc, facts[4], facts[5], facts[6], P[0][0], P[0][1], P[0][2], P[1][0], P[1][1], P[1][2], P[2][0], P[2][1], P[2][2], curve(0.18f), apart); S = b; return S.c_str(); }

/* ---------- a finished piece of the upright picture, as RGBA ---------- */
API int raw_piece(int X, int Y, int W, int H, u8 *to) {
  if (!ready || X < 0 || Y < 0 || W < 1 || H < 1) return -1; const bool side = flipv & 4; const int fw = cw, fh = ch; // the picture as the sensor lies
  int x = side ? Y : X, y = side ? X : Y, w = side ? H : W, h = side ? W : H; if (flipv & 1) x = fw - x - w; if (flipv & 2) y = fh - y - h; if (x < 0 || y < 0 || x + w > fw || y + h > fh) return -2; x += cx; y += cy;
  const bool bend = warpInit(); int sx = x, sy = y, sw = w, sh = h;
  if (bend) { double l = 1e9, t = 1e9, r = -1e9, b = -1e9; for (int p = 0; p < 3; p++) for (int i = 0; i <= 64; i++) for (int e = 0; e < 4; e++) { double u = i / 64.0, ox, oy; from(p, e < 2 ? x + u * w : e == 2 ? x : x + w, e < 2 ? (e ? y + h : y) : y + u * h, ox, oy); l = std::min(l, ox); r = std::max(r, ox); t = std::min(t, oy); b = std::max(b, oy); } sx = std::min(aw - 4, std::max(0, int(floor(l)) - 3)); sy = std::min(ah - 4, std::max(0, int(floor(t)) - 3)); sw = std::max(4, std::min(aw, int(ceil(r)) + 4) - sx); sh = std::max(4, std::min(ah, int(ceil(b)) + 4) - sy); }
  Piece p; if (whole) { p = { R->imgdata.image, R->imgdata.sizes.width, R->imgdata.sizes.height, 0, 0 }; if (!p.d) return -3; } else { int e = develop(sx, sy, sw, sh, false, p); if (e) return e; }
  const int cols = R->imgdata.idata.colors; const float k = 1 / white; const bool maps = !whole && (!gains.empty() || !vigs.empty()); vf line(size_t(w) * 3);
  for (int r = 0; r < h; r++) {
    const int gy = y + r; float gl[3] = { 1, 1, 1 }, gn[3] = { 1, 1, 1 }; 
    for (int c = 0; c < w; c++) {
      const int gx = x + c; float v[4] = { 0, 0, 0, 0 }, o[3], t[3];
      if (!bend) { const u16 *q = p.d[size_t(gy - p.y) * p.w + gx - p.x]; for (int i = 0; i < 4; i++) v[i] = q[i] * k; }
      else for (int i = 0; i < 3; i++) { double ux, uy; from(i, gx, gy, ux, uy); ux -= p.x; uy -= p.y; ux = std::min(std::max(ux, 1.0), p.w - 3.0); uy = std::min(std::max(uy, 1.0), p.h - 3.0); int ix = int(ux), iy = int(uy); float fx = ux - ix, fy = uy - iy; auto cub = [](float f, float *w) { w[0] = ((-0.5f * f + 1) * f - 0.5f) * f; w[1] = (1.5f * f - 2.5f) * f * f + 1; w[2] = ((-1.5f * f + 2) * f + 0.5f) * f; w[3] = (0.5f * f - 0.5f) * f * f; }; float wx[4], wy[4], s = 0; cub(fx, wx); cub(fy, wy); for (int a = 0; a < 4; a++) { const u16(*q)[4] = p.d + size_t(iy + a - 1) * p.w + ix - 1; s += wy[a] * (wx[0] * q[0][i] + wx[1] * q[1][i] + wx[2] * q[2][i] + wx[3] * q[3][i]); } v[i] = std::max(0.f, s) * k; }
      if (maps) { if (!(c & 15)) { if (c) memcpy(gl, gn, sizeof gl); else shade(gx, gy, gl); shade(gx + 16, gy, gn); } float f = (c & 15) / 16.f; for (int i = 0; i < 3; i++) v[i] *= gl[i] + (gn[i] - gl[i]) * f; }
      if (cols == 1) o[0] = o[1] = o[2] = v[0]; else for (int i = 0; i < 3; i++) o[i] = M[i][0] * v[0] + M[i][1] * v[1] + M[i][2] * v[2] + M[i][3] * v[3];
      if (useLoc) { float z = local(gx, gy, o); o[0] *= z; o[1] *= z; o[2] *= z; }
      for (int i = 0; i < 3; i++) t[i] = std::max(0.f, P[i][0] * o[0] + P[i][1] * o[1] + P[i][2] * o[2]); tone(t, &line[size_t(c) * 3]);
    }
    for (int c = 0; c < w; c++) { int dx = flipv & 1 ? w - 1 - c : c, dy = flipv & 2 ? h - 1 - r : r; u8 *q = to + (side ? size_t(dx) * W + dy : size_t(dy) * W + dx) * 4; for (int i = 0; i < 3; i++) q[i] = u8(line[size_t(c) * 3 + i] * 255 + 0.5f); q[3] = 255; }
  }
  return 0;
}
// several workers can share the work on one picture: each reads the file, one fits the look and hands it to the others
struct Look { float lut[LN], P[3][3], M[3][4], apart; int useLoc, outP3, sat; };
API int raw_looksize() { return sizeof(Look); }
API void raw_getlook(Look *l) { memcpy(l->lut, lut.data(), sizeof l->lut); memcpy(l->P, P, sizeof P); memcpy(l->M, M, sizeof M); l->apart = apart; l->useLoc = useLoc; l->outP3 = outP3; l->sat = R->imgdata.params.user_sat; }
API void raw_setlook(const Look *l) { lut.assign(l->lut, l->lut + LN); memcpy(P, l->P, sizeof P); memcpy(M, l->M, sizeof M); apart = l->apart; useLoc = l->useLoc; outP3 = l->outP3; R->imgdata.params.user_sat = l->sat; ready = true; }
API void *raw_mem(size_t n) { return malloc(n); } API void raw_free(void *p) { free(p); } API void raw_close() { delete R; R = nullptr; big.clear(); big.shrink_to_fit(); prev = Pic(); lut.clear(); ready = false; }
