/* Small bridge between the page and Cisco's OpenH264 encoder (BSD), compiled to h264.wasm. Constant quality: every picture gets the same quantizer. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "codec_api.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <pthread.h>
extern "C" int pthread_attr_setschedpolicy(pthread_attr_t *, int) { return 0; } /* named by code that one thread never reaches */
extern "C" int pthread_attr_setscope(pthread_attr_t *, int) { return 0; }
#define API extern "C" EMSCRIPTEN_KEEPALIVE
#else
#define API extern "C"
#endif
static ISVCEncoder *e; static int W, H; static uint8_t *out; static int cap, len;
extern int WelsIdrId;
API void enc_close(void) { if (e) { e->Uninitialize(); WelsDestroySVCEncoder(e); e = NULL; } }
/* prim, trc, mat: colour codes of the standard, 2 when unknown; full: 0 to 255 instead of 16 to 235 */
API int enc_open(int w, int h, float fps, int qp, int prim, int trc, int mat, int full) {
  enc_close(); if (WelsCreateSVCEncoder(&e)) return -1; int quiet = WELS_LOG_QUIET; e->SetOption(ENCODER_OPTION_TRACE_LEVEL, &quiet); SEncParamExt p; e->GetDefaultParams(&p); W = w; H = h;
  p.iUsageType = CAMERA_VIDEO_REAL_TIME; p.iPicWidth = w; p.iPicHeight = h; p.fMaxFrameRate = fps > 60 ? 60 : fps; p.iRCMode = RC_OFF_MODE; p.iTargetBitrate = p.iMaxBitrate = UNSPECIFIED_BIT_RATE; p.iMinQp = 0; p.iMaxQp = 51;
  p.iTemporalLayerNum = 1; p.iSpatialLayerNum = 1; p.uiIntraPeriod = 0; p.iNumRefFrame = 1; p.iEntropyCodingModeFlag = 1; p.iComplexityMode = LOW_COMPLEXITY; p.iMultipleThreadIdc = 1; p.eSpsPpsIdStrategy = CONSTANT_ID;
  p.bEnableFrameSkip = false; p.bEnableSceneChangeDetect = false; p.bEnableBackgroundDetection = false; p.bEnableAdaptiveQuant = false; p.bEnableDenoise = false; p.bEnableLongTermReference = false; p.iLoopFilterDisableIdc = 0; p.bPrefixNalAddingCtrl = false; p.bEnableSSEI = false;
  SSpatialLayerConfig &l = p.sSpatialLayers[0]; l.iVideoWidth = w; l.iVideoHeight = h; l.fFrameRate = p.fMaxFrameRate; l.iDLayerQp = qp; l.iSpatialBitrate = l.iMaxSpatialBitrate = UNSPECIFIED_BIT_RATE; l.uiProfileIdc = PRO_HIGH; l.uiLevelIdc = LEVEL_UNKNOWN; l.sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;
  l.bVideoSignalTypePresent = true; l.uiVideoFormat = VF_UNDEF; l.bFullRange = full; l.bColorDescriptionPresent = prim != 2 || trc != 2 || mat != 2; l.uiColorPrimaries = prim; l.uiTransferCharacteristics = trc; l.uiColorMatrix = mat;
  int r = e->InitializeExt(&p); if (r) { WelsDestroySVCEncoder(e); e = NULL; return r > 0 ? -r : r; } int f = videoFormatI420; e->SetOption(ENCODER_OPTION_DATAFORMAT, &f); return 0;
}
API uint8_t *enc_out(void) { return out; }
API int enc_picture(uint8_t *d, double ms, int key, int id) { /* bytes made, with start codes; below 0: failed. id: number of a full picture */
  WelsIdrId = id;
  SSourcePicture s; memset(&s, 0, sizeof s); s.iColorFormat = videoFormatI420; s.iPicWidth = W; s.iPicHeight = H; s.iStride[0] = W; s.iStride[1] = s.iStride[2] = W / 2; s.pData[0] = d; s.pData[1] = d + W * H; s.pData[2] = d + W * H * 5 / 4; s.uiTimeStamp = (long long)ms;
  if (key) e->ForceIntraFrame(true); SFrameBSInfo i; memset(&i, 0, sizeof i); if (e->EncodeFrame(&s, &i)) return -1; len = 0; if (i.eFrameType == videoFrameTypeSkip) return 0;
  for (int k = 0; k < i.iLayerNum; k++) { SLayerBSInfo &l = i.sLayerInfo[k]; int n = 0; for (int j = 0; j < l.iNalCount; j++) n += l.pNalLengthInByte[j]; if (len + n > cap) out = (uint8_t *)realloc(out, cap = (len + n) * 3 / 2); memcpy(out + len, l.pBsBuf, n); len += n; }
  return len;
}
/* one plane made smaller: Lanczos with three lobes, first the columns, then the rows. shift: how far colour sits to the left */
#include <math.h>
struct Taps { int n; int *at; float *w; };
static Taps taps(int m, float k, float shift) {
  float wide = 3 * (k > 1 ? k : 1); Taps t; t.n = (int)ceilf(wide) * 2 + 1; t.at = (int *)malloc(m * sizeof(int)); t.w = (float *)malloc(m * t.n * sizeof(float));
  for (int i = 0; i < m; i++) { float c = (i + 0.5f + shift) * k - 0.5f - shift, sum = 0, *w = t.w + i * t.n; int a = (int)floorf(c) - (int)ceilf(wide) + 1; t.at[i] = a; for (int j = 0; j < t.n; j++) { float x = fabsf((a + j - c) / (k > 1 ? k : 1)), p = (float)M_PI * x; w[j] = x < 1e-6f ? 1 : x >= 3 ? 0 : 3 * sinf(p) * sinf(p / 3) / (p * p); sum += w[j]; } for (int j = 0; j < t.n; j++) w[j] /= sum; } return t;
}
API void shrink(const uint8_t *s, int sw, int sh, uint8_t *d, int dw, int dh, float shift) {
  Taps X = taps(dw, sw / (float)dw, shift), Y = taps(dh, sh / (float)dh, 0); int pad = X.n + 8; float *row = (float *)malloc((sw + 2 * pad) * sizeof(float)), *r = row + pad;
  for (int y = 0; y < dh; y++) {
    memset(r, 0, sw * sizeof(float)); for (int j = 0; j < Y.n; j++) { int q = Y.at[y] + j; q = q < 0 ? 0 : q >= sh ? sh - 1 : q; const uint8_t *a = s + q * sw; const float w = Y.w[y * Y.n + j]; for (int x = 0; x < sw; x++) r[x] += a[x] * w; }
    for (int x = 1; x <= pad; x++) { r[-x] = r[0]; r[sw - 1 + x] = r[sw - 1]; }
    for (int x = 0; x < dw; x++) { const float *a = r + X.at[x], *w = X.w + x * X.n; float v = 0.5f; for (int j = 0; j < X.n; j++) v += a[j] * w[j]; d[y * dw + x] = v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }
  }
  free(row); free(X.at); free(X.w); free(Y.at); free(Y.w);
}
API uint8_t *mem_new(int n) { return (uint8_t *)malloc(n); }
API void mem_free(void *p) { free(p); }
#ifndef __EMSCRIPTEN__
#include <stdio.h>
int main(int c, char **v) { int w = atoi(v[1]), h = atoi(v[2]), qp = atoi(v[3]), n = w * h * 3 / 2, k = 0; uint8_t *b = mem_new(n); int r = enc_open(w, h, 30, qp, 1, 1, 1, 0); fprintf(stderr, "open %d\n", r); while (fread(b, 1, n, stdin) == (size_t)n) { int z = enc_picture(b, k * 1000. / 30, k % 60 == 0, k / 60 & 1); fwrite(enc_out(), 1, z, stdout); k++; } return 0; }
#else
int main() { return 0; }
#endif
