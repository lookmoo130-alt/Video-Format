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
API uint8_t *mem_new(int n) { return (uint8_t *)malloc(n); }
API void mem_free(void *p) { free(p); }
#ifndef __EMSCRIPTEN__
#include <stdio.h>
int main(int c, char **v) { int w = atoi(v[1]), h = atoi(v[2]), qp = atoi(v[3]), n = w * h * 3 / 2, k = 0; uint8_t *b = mem_new(n); int r = enc_open(w, h, 30, qp, 1, 1, 1, 0); fprintf(stderr, "open %d\n", r); while (fread(b, 1, n, stdin) == (size_t)n) { int z = enc_picture(b, k * 1000. / 30, k % 60 == 0, k / 60 & 1); fwrite(enc_out(), 1, z, stdout); k++; } return 0; }
#else
int main() { return 0; }
#endif
