// h264_cedar / hevc_cedar: FFmpeg decoders on the Allwinner video engine of the TrimUI Brick (A133) and the Anbernic
// H700, through the CedarC libraries (/usr/lib on the Brick, the pak's cedar-h700 on the H700), loaded at run
// time. Copied into FFmpeg's libavcodec by build/deps.sh; mpv picks them
// with --vd=lavc:h264_cedar,lavc:hevc_cedar and falls back to the normal decoders when init fails (no engine,
// 10-bit H.264, too big). If the engine fails later in a file, this decoder carries on in software itself.
// The engine part is Tuner's hwdec.c (CedarC 1.3.0 struct layout, checked against the library: memops at byte
// 136, VE ops at 152, proc info at 180).
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "libavutil/mem.h"
#include "libavutil/opt.h"
#include "avcodec.h"
#include "bsf.h"
#include "codec_internal.h"
#include "decode.h"

// --- CedarC ------------------------------------------------------------------------------------------------------
typedef struct { int eCodecFormat, nWidth, nHeight, nFrameRate, nFrameDuration, nAspectRatio, bIs3DStream, nCodecSpecificDataLen;
  char *pCodecSpecificData; int bSecureStreamFlag, bSecureStreamFlagLevel1, bIsFramePackage, h265ReferencePictureNum, bReOpenEngine, bIsFrameCtsTestFlag; } VideoStreamInfo;
typedef struct { int bScaleDownEn, bRotationEn, bSecOutputEn, nHorizonScaleDownRatio, nVerticalScaleDownRatio, nSDWidth, nSDHeight, bAnySizeSD,
  nSecHorizonScaleDownRatio, nSecVerticalScaleDownRatio, nRotateDegree, bThumbnailMode, eOutputPixelFormat, eSecOutputPixelFormat, bNoBFrames,
  bDisable3D, bSupportMaf, bDispErrorFrame, nVbvBufferSize, nFrameBufferNum, bSecureosEn, bGpuBufValid, nAlignStride, bIsSoftDecoderFlag,
  bVirMallocSbm, bSupportPallocBufBeforeDecode, nDeInterlaceHoldingFrameBufferNum, nDisplayHoldingFrameBufferNum, nRotateHoldingFrameBufferNum,
  nDecodeSmoothFrameBufferNum, bIsTvStream, nLbcLossyComMod; unsigned bIsLossy, bRcEn;
  void *memops; int eCtlAfbcMode, eCtlIptvMode; void *veOpsS; void *pVeOpsSelf; int bConvertVp910bitTo8bit; unsigned nVeFreq;
  int bCalledByOmxFlag, bSetProcInfoEnable, nSetProcInfoFreq, nChannelNum, nSupportMaxWidth, nSupportMaxHeight, commonConfigFlag, bATMFlag; } VConfig;
_Static_assert(__builtin_offsetof(VConfig, memops) == 136, "CedarC 1.3 VConfig: memops at 136");
_Static_assert(__builtin_offsetof(VConfig, veOpsS) == 152, "CedarC 1.3 VConfig: veOpsS at 152");
_Static_assert(__builtin_offsetof(VConfig, bSetProcInfoEnable) == 180, "CedarC 1.3 VConfig: proc info at 180");
// CedarC 1.2 (H700, build/cedarc.sh): no nSDWidth/nSDHeight/bAnySizeSD, no lossy fields.
typedef struct { int bScaleDownEn, bRotationEn, bSecOutputEn, nHorizonScaleDownRatio, nVerticalScaleDownRatio,
  nSecHorizonScaleDownRatio, nSecVerticalScaleDownRatio, nRotateDegree, bThumbnailMode, eOutputPixelFormat, eSecOutputPixelFormat, bNoBFrames,
  bDisable3D, bSupportMaf, bDispErrorFrame, nVbvBufferSize, nFrameBufferNum, bSecureosEn, bGpuBufValid, nAlignStride, bIsSoftDecoderFlag,
  bVirMallocSbm, bSupportPallocBufBeforeDecode, nDeInterlaceHoldingFrameBufferNum, nDisplayHoldingFrameBufferNum, nRotateHoldingFrameBufferNum,
  nDecodeSmoothFrameBufferNum, bIsTvStream; void *memops; } VConfig12;
_Static_assert(__builtin_offsetof(VConfig12, memops) == 112, "CedarC 1.2 VConfig: memops at 112");
typedef struct { char *pData; int nLength; int64_t nPts, nPcr; int bIsFirstPart, bIsLastPart, nID, nStreamIndex, bValid; unsigned bVideoInfoFlag; void *pVideoInfo; } VideoStreamDataInfo;
typedef struct { int nID, nStreamIndex, ePixelFormat, nWidth, nHeight, nLineStride, nTopOffset, nLeftOffset, nBottomOffset, nRightOffset,
  nFrameRate, nAspectRatio, bIsProgressive, bTopFieldFirst, bRepeatTopField; int64_t nPts, nPcr; char *pData0, *pData1, *pData2, *pData3; } VideoPicture;
typedef struct { int (*open)(void); int (*open2)(void *, void *); void (*close)(void); int (*total_size)(void); void *(*palloc)(int, void *, void *);
  void *(*palloc_no_cache)(int, void *, void *); void (*pfree)(void *, void *, void *); void (*flush_cache)(void *, int); } ScMemOpsS;
typedef struct { int (*open)(void); void (*close)(void); int (*total_size)(void); void *(*palloc)(int, void *, void *);
  void (*pfree)(void *, void *, void *); void (*flush_cache)(void *, int); } ScMemOpsS12;
enum { FMT_H264 = 0x115, FMT_H265 = 0x116, PIX_YV12 = 4, R_NOFB = 4, R_NOBS = 5, R_RESCHANGE = 6 };

static void (*AddVDPlugin)(void);
static void *(*CreateVideoDecoder)(void);
static void (*DestroyVideoDecoder)(void *);
static int (*InitializeVideoDecoder)(void *, VideoStreamInfo *, VConfig *);
static int (*DecodeVideoStream)(void *, int, int, int, int64_t);
static int (*RequestVideoStreamBuffer)(void *, int, char **, int *, char **, int *, int);
static int (*SubmitVideoStreamData)(void *, VideoStreamDataInfo *, int);
static VideoPicture *(*RequestPicture)(void *, int);
static int (*ReturnPicture)(void *, VideoPicture *);
static void *(*MemAdapterGetOpsS)(void);
static void *mem;                         // the library's own table, handed back to it
static void (*flush_cache)(void *, int);
static int v12;                           // CedarC 1.2: build/cedarc.sh marks its libvdecoder
static atomic_int busy;   // the video engine is one: one decoder at a time

// Pictures handed out where the engine left them (cedar_direct, set by src/gpu.c: the GPU reads them there). The frame's
// last reference may go on any thread, and after the decoder has closed: it only puts the picture on this list, and
// the decoder gives it back to the engine on its own thread. kino_ion_hold (build/cedar-ion.py) keeps the memory.
atomic_int cedar_direct;
static int (*kino_ion_hold)(void *, unsigned *);
static void (*kino_ion_release)(void *);
enum { HOLD = 12, HOLD_MAX = HOLD - 2 };   // pictures the engine may have out; beyond HOLD_MAX they are copied
typedef struct { pthread_mutex_t lock; int refs, open, nback; unsigned serial; VideoPicture *back[HOLD]; } Pool;
typedef struct { Pool *pool; VideoPicture *pic; void *mem; } Held;
static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { const void *mem; int fd, n; unsigned serial, id; } out_now[4 * HOLD];   // what is out, for cedar_dmabuf()

// The dma-buf behind a frame's brightness plane, -1 if it isn't one of the engine's. serial: another decoder, other buffers.
// id: the buffer itself; the descriptor's number goes to another buffer once this one is freed.
int cedar_dmabuf(const void *y, unsigned *serial, unsigned *id);
int cedar_dmabuf(const void *y, unsigned *serial, unsigned *id) {
  int fd = -1;
  pthread_mutex_lock(&out_lock);
  for (int i = 0; i < FF_ARRAY_ELEMS(out_now); i++) if (out_now[i].n && out_now[i].mem == y) { fd = out_now[i].fd; *serial = out_now[i].serial; *id = out_now[i].id; break; }
  pthread_mutex_unlock(&out_lock);
  return fd;
}
static int out_add(const void *mem, int fd, unsigned serial, unsigned id) {
  int at = -1;
  pthread_mutex_lock(&out_lock);
  for (int i = 0; i < FF_ARRAY_ELEMS(out_now); i++) {
    if (out_now[i].n && out_now[i].mem == mem) { at = i; break; }
    if (!out_now[i].n && at < 0) at = i;
  }
  if (at >= 0) { out_now[at].mem = mem; out_now[at].fd = fd; out_now[at].serial = serial; out_now[at].id = id; out_now[at].n++; }
  pthread_mutex_unlock(&out_lock);
  return at;
}
static void out_del(const void *mem) {
  pthread_mutex_lock(&out_lock);
  for (int i = 0; i < FF_ARRAY_ELEMS(out_now); i++) if (out_now[i].n && out_now[i].mem == mem) { out_now[i].n--; break; }
  pthread_mutex_unlock(&out_lock);
}
static void pool_unref(Pool *p) {   // called locked
  int last = --p->refs == 0;
  pthread_mutex_unlock(&p->lock);
  if (last) { pthread_mutex_destroy(&p->lock); av_free(p); }
}
static void held_free(void *opaque, uint8_t *data) {
  (void)data;
  Held *h = opaque; Pool *p = h->pool;
  out_del(h->mem);
  kino_ion_release(h->mem);
  pthread_mutex_lock(&p->lock);
  if (p->open) p->back[p->nback++] = h->pic;   // never full: at most HOLD_MAX are out
  pool_unref(p);
  av_free(h);
}

typedef struct { void *dec; Pool *pool; AVBSFContext *bsf; AVRational tb; AVPacket *tmp; int failed, in, out, in_seen, waited, hw, hh; } HwDec;   // since the last picture: in_seen: in, then; waited: ms; hw, hh: the size when the engine halves it, else 0

// The 1.2 engine library does HEVC only on the versions it lists (0x31010, 0x30111 and a few old ones). The H700's,
// 0x33010, is not listed, but decodes HEVC exactly as 0x31010 does (checked frame by frame against software), so that is
// what the library is told: for this one version, and for HEVC only. Told 0x30111 it opens, and gives out no picture.
// Any other version is passed on as it is: the library then refuses HEVC and the file is decoded in software.
// The library also sets the engine's registers by the version, so don't add one here without comparing its pictures.
static int hevc_now;
static uint64_t (*real_version)(void *);
static uint64_t ve_version(void *ve) {
  uint64_t v = real_version(ve);
  return hevc_now && v == 0x3301000012011 ? 0x3101000012011 : v;
}
enum { VE_OPS_VERSION = 7 };   // getIcVeVersion's place in 1.2's VeOpsS (ve/include/veInterface.h)

// libVE is Android code: its stack check reads a word 0x28 bytes into each thread's memory and aborts when that changes
// during a call. Here that is the first library's thread-local data, whatever that is (libasound moved it, and it did).
// The program's own comes before every library's, so these four words, never written, keep the place still.
static _Thread_local volatile long android_guard[4] __attribute__((aligned(16)));

static int hw_available(void) {
  static int state = -1;
  if (state >= 0) return state;
  state = 0;
  const char *libs[] = { "libcdc_base.so", "libVE.so", "libMemAdapter.so", "libvideoengine.so", "libvdecoder.so" };
  if ((char *)&android_guard[3] - (char *)__builtin_thread_pointer() != 0x28) return 0;
  for (int i = 0; i < 5; i++) if (!dlopen(libs[i], RTLD_NOW | RTLD_GLOBAL)) return 0;
  #define SYM(n) do { *(void **)&n = dlsym(RTLD_DEFAULT, #n); if (!n) return 0; } while (0)
  SYM(AddVDPlugin); SYM(CreateVideoDecoder); SYM(DestroyVideoDecoder); SYM(InitializeVideoDecoder); SYM(DecodeVideoStream);
  SYM(RequestVideoStreamBuffer); SYM(SubmitVideoStreamData); SYM(RequestPicture); SYM(ReturnPicture); SYM(MemAdapterGetOpsS);
  #undef SYM
  AddVDPlugin();
  v12 = dlsym(RTLD_DEFAULT, "kino_cedarc_12") != NULL;
  if (v12 && (access("/dev/cedar_dev", R_OK | W_OK) || access("/dev/ion", R_OK))) return 0;   // 1.2 crashes without them
  if (v12) {
    void **(*ops)(int) = (void **(*)(int))dlsym(RTLD_DEFAULT, "GetVeOpsS"), **t = ops ? ops(0) : NULL;
    if (!t || !t[VE_OPS_VERSION]) return 0;
    real_version = (uint64_t (*)(void *))t[VE_OPS_VERSION]; t[VE_OPS_VERSION] = (void *)ve_version;
  }
  if (v12) {
    *(void **)&kino_ion_hold = dlsym(RTLD_DEFAULT, "kino_ion_hold");
    *(void **)&kino_ion_release = dlsym(RTLD_DEFAULT, "kino_ion_release");
  }
  if (!(mem = MemAdapterGetOpsS())) return 0;
  flush_cache = v12 ? ((ScMemOpsS12 *)mem)->flush_cache : ((ScMemOpsS *)mem)->flush_cache;
  if ((v12 ? ((ScMemOpsS12 *)mem)->open() : ((ScMemOpsS *)mem)->open()) < 0) return 0;
  state = 1;
  return 1;
}

static void hw_close(HwDec *d) {   // d: from hw_open, which has taken the engine (busy)
  if (!d) return;
  if (d->pool) {
    pthread_mutex_lock(&d->pool->lock);
    d->pool->open = 0;
    for (int i = 0; i < d->pool->nback; i++) ReturnPicture(d->dec, d->pool->back[i]);
    pool_unref(d->pool);
  }
  if (d->dec) DestroyVideoDecoder(d->dec);
  av_bsf_free(&d->bsf); av_packet_free(&d->tmp);
  av_free(d);
  atomic_store(&busy, 0);
}

static HwDec *hw_open(const AVCodecParameters *par, AVRational time_base, double fps) {
  int h265 = par->codec_id == AV_CODEC_ID_HEVC;
  if (!hw_available()) return NULL;
  int ten = h265 && v12;   // the 1.2 engine also takes 10-bit HEVC, and gives it out as 8-bit
  if (par->format != AV_PIX_FMT_NONE && par->format != AV_PIX_FMT_YUV420P && par->format != AV_PIX_FMT_YUVJ420P && !(ten && par->format == AV_PIX_FMT_YUV420P10)) return NULL;   // 10-bit, 4:2:2
  // The pixel format may not be known yet when mpv opens the decoder: the profile tells 10-bit too.
  if (h265 && ((par->profile == AV_PROFILE_HEVC_MAIN_10 && !ten) || par->profile == AV_PROFILE_HEVC_REXT)) return NULL;
  if (!h265 && par->profile >= AV_PROFILE_H264_HIGH_10 && par->profile != AV_PROFILE_H264_CONSTRAINED_BASELINE) return NULL;
  if (par->bits_per_raw_sample > (ten ? 10 : 8)) return NULL;
  if (par->width > 4096 || par->height > 2304) return NULL;
  for (int i = 0, z = 0; !atomic_compare_exchange_strong(&busy, &z, 1); i++, z = 0) {   // a closing decoder: wait a moment
    if (i > 40) return NULL;
    usleep(20000);
  }
  hevc_now = h265;
  HwDec *d = av_mallocz(sizeof *d);
  if (!d) { atomic_store(&busy, 0); return NULL; }
  d->tb = time_base;
  if (!(d->tmp = av_packet_alloc())) goto fail;
  if (par->extradata_size && par->extradata[0] == 1) {   // avcC / hvcC (mp4, mkv): the engine wants Annex B
    if (av_bsf_alloc(av_bsf_get_by_name(h265 ? "hevc_mp4toannexb" : "h264_mp4toannexb"), &d->bsf) < 0) goto fail;
    if (avcodec_parameters_copy(d->bsf->par_in, par) < 0) goto fail;
    d->bsf->time_base_in = time_base;
    if (av_bsf_init(d->bsf) < 0) goto fail;
  }
  if (!(d->dec = CreateVideoDecoder())) goto fail;
  static union { VideoStreamInfo v; char pad[1024]; } info; static union { VConfig v; VConfig12 v12; char pad[4096]; } conf;   // padded: room for fields we don't know
  memset(&info, 0, sizeof info); memset(&conf, 0, sizeof conf);
  if (fps <= 0) fps = 25;
  info.v.eCodecFormat = h265 ? FMT_H265 : FMT_H264; info.v.nWidth = par->width; info.v.nHeight = par->height;
  info.v.nFrameRate = (int)(fps * 1000); info.v.nFrameDuration = (int)(1e6 / fps); info.v.bIsFramePackage = 1;
  if (!d->bsf && par->extradata_size) { info.v.pCodecSpecificData = (char *)par->extradata; info.v.nCodecSpecificDataLen = par->extradata_size; }
  #define CONF(c) do { c.eOutputPixelFormat = PIX_YV12; c.nDeInterlaceHoldingFrameBufferNum = 2; c.nDisplayHoldingFrameBufferNum = 3; \
    c.nDecodeSmoothFrameBufferNum = 3; c.memops = mem; } while (0)
  if (v12) {
    CONF(conf.v12); conf.v12.nAlignStride = 32;   // the GPU takes a picture only with its colour rows on 16
    if (atomic_load(&cedar_direct) && kino_ion_hold && kino_ion_release && par->width <= 1920 && par->height <= 1088 && (d->pool = av_mallocz(sizeof *d->pool))) {
      static unsigned serial;
      pthread_mutex_init(&d->pool->lock, NULL);
      d->pool->refs = d->pool->open = 1; d->pool->serial = ++serial;
      conf.v12.nDisplayHoldingFrameBufferNum = HOLD;
    }
    if (par->width / 2 >= 720) {   // shortcut: 720 is the widest H700 screen; pass the real width in if HDMI output matters. The engine halves the picture for free: a quarter of the pixels to copy and scale
      conf.v12.bScaleDownEn = conf.v12.nHorizonScaleDownRatio = conf.v12.nVerticalScaleDownRatio = 1;   // ratio: a shift, 1 = half
      d->hw = par->width / 2; d->hh = par->height / 2;
    }
  } else CONF(conf.v);
  #undef CONF
  if (InitializeVideoDecoder(d->dec, &info.v, &conf.v) != 0) goto fail;
  return d;
fail:
  hw_close(d);
  return NULL;
}

static int submit(HwDec *d, const AVPacket *p) {
  char *b0, *b1; int l0, l1;
  if (RequestVideoStreamBuffer(d->dec, p->size, &b0, &l0, &b1, &l1, 0) != 0 || l0 + l1 < p->size) return AVERROR(EAGAIN);
  if (p->size <= l0) memcpy(b0, p->data, p->size);
  else { memcpy(b0, p->data, l0); memcpy(b1, p->data + l0, p->size - l0); }
  VideoStreamDataInfo di; memset(&di, 0, sizeof di);
  di.pData = b0; di.nLength = p->size; di.bIsFirstPart = di.bIsLastPart = 1; di.bValid = 1;
  di.nPts = p->pts == AV_NOPTS_VALUE ? -1 : av_rescale_q(p->pts, d->tb, (AVRational){ 1, 1000000 });
  if (SubmitVideoStreamData(d->dec, &di, 0) != 0) { d->failed = 1; return AVERROR_EXTERNAL; }
  d->in++;
  return 0;
}

// AVERROR(EAGAIN): the engine is full and pkt was not taken (take pictures, then send it again). 0: taken.
static int hw_send(HwDec *d, AVPacket *pkt) {
  if (d->failed) return AVERROR_EXTERNAL;
  if (!d->bsf) return submit(d, pkt);
  for (int taken = 0; ; ) {   // what the filter still holds goes first, then pkt
    int r;
    if (d->tmp->size && (r = submit(d, d->tmp)) < 0) return r == AVERROR(EAGAIN) && taken ? 0 : r;   // full: tmp is kept for next time
    av_packet_unref(d->tmp);
    r = av_bsf_receive_packet(d->bsf, d->tmp);
    if (r == AVERROR(EAGAIN)) {   // it holds nothing
      if (taken) return 0;
      if ((r = av_bsf_send_packet(d->bsf, pkt)) < 0) return r;
      taken = 1;
    } else if (r == AVERROR_INVALIDDATA) av_log(NULL, AV_LOG_WARNING, "video engine: a damaged packet skipped\n");   // the filter has dropped it
    else if (r < 0) return r;   // out of memory: software, which starts again from the keyframe
  }
}

// The engine's picture as it is, for the GPU. 0: not possible for this one, copy it.
static int direct_picture(HwDec *d, VideoPicture *p, AVFrame *f) {
  Pool *pool = d->pool;
  int stride = p->nLineStride, bh = p->nHeight, w = d->hw ? d->hw : p->nRightOffset, h = d->hw ? d->hh : p->nBottomOffset;
  if (!pool || !atomic_load(&cedar_direct) || stride <= 0 || stride % 32 || (bh & 1) || w <= 0 || h <= 0 || w > stride || h > bh ||
      (!d->hw && (p->nLeftOffset || p->nTopOffset))) return 0;
  pthread_mutex_lock(&pool->lock);
  int out = pool->refs - 1 + pool->nback;
  pthread_mutex_unlock(&pool->lock);
  if (out >= HOLD_MAX) return 0;
  Held *held = av_mallocz(sizeof *held);
  if (!held) return 0;
  unsigned id = 0;
  int fd = kino_ion_hold(p->pData0, &id), size = stride * bh * 3 / 2;
  if (fd < 0) { av_free(held); return 0; }
  *held = (Held){ pool, p, p->pData0 };
  if (out_add(p->pData0, fd, pool->serial, id) < 0 || !(f->buf[0] = av_buffer_create((uint8_t *)p->pData0, size, held_free, held, AV_BUFFER_FLAG_READONLY))) {
    out_del(p->pData0); kino_ion_release(p->pData0); av_free(held);
    return 0;
  }
  pthread_mutex_lock(&pool->lock); pool->refs++; pthread_mutex_unlock(&pool->lock);
  flush_cache(p->pData0, size);   // the CPU still reads some of it: black bars, the accent colour, filters
  f->format = AV_PIX_FMT_YUV420P; f->width = w & ~1; f->height = h & ~1;
  f->data[0] = (uint8_t *)p->pData0; f->data[2] = f->data[0] + stride * bh; f->data[1] = f->data[2] + stride / 2 * (bh / 2);
  f->linesize[0] = stride; f->linesize[1] = f->linesize[2] = stride / 2;
  f->pts = p->nPts;
  return 1;
}

// YV12 from the engine (Y, then V, then U; chroma rows half the luma stride) into a yuv420p frame, cropped.
static int copy_picture(HwDec *d, VideoPicture *p, AVFrame *f) {
  int bw = p->nWidth, bh = p->nHeight, stride = p->nLineStride > 0 ? p->nLineStride : bw;
  int x0 = p->nLeftOffset, y0 = p->nTopOffset, x1 = p->nRightOffset, y1 = p->nBottomOffset;
  if (x1 <= x0 || x1 > bw) { x0 = 0; x1 = bw; }
  if (y1 <= y0 || y1 > bh) { y0 = 0; y1 = bh; }
  if (d->hw) { x0 = y0 = 0; x1 = FFMIN(d->hw, bw); y1 = FFMIN(d->hh, bh); }   // halved: don't trust full-size offsets
  int w = (x1 - x0) & ~1, h = (y1 - y0) & ~1;
  flush_cache(p->pData0, stride * bh * 3 / 2);
  f->format = AV_PIX_FMT_YUV420P; f->width = w; f->height = h;
  if (av_frame_get_buffer(f, 32) < 0) return AVERROR(ENOMEM);
  const uint8_t *Y = (const uint8_t *)p->pData0, *V = Y + stride * bh, *U = V + (stride / 2) * (bh / 2);
  for (int y = 0; y < h; y++) memcpy(f->data[0] + y * f->linesize[0], Y + (y0 + y) * stride + x0, w);
  for (int y = 0; y < h / 2; y++) {
    memcpy(f->data[1] + y * f->linesize[1], U + (y0 / 2 + y) * (stride / 2) + x0 / 2, w / 2);
    memcpy(f->data[2] + y * f->linesize[2], V + (y0 / 2 + y) * (stride / 2) + x0 / 2, w / 2);
  }
  f->pts = p->nPts;
  return 0;
}

// 1: a picture in f; 0: none yet; <0: the engine failed. eos: nothing more will be sent, give out what is held back.
static int hw_receive(HwDec *d, AVFrame *f, int eos) {
  if (d->waited > 1000) d->failed = 1;   // plenty to work on, and nothing out: not a stream it can do, or no longer
  if (d->failed) return AVERROR_EXTERNAL;
  for (int tries = 0; tries < 4; tries++) {
    if (d->pool) {
      pthread_mutex_lock(&d->pool->lock);
      while (d->pool->nback) ReturnPicture(d->dec, d->pool->back[--d->pool->nback]);
      pthread_mutex_unlock(&d->pool->lock);
    }
    VideoPicture *p = RequestPicture(d->dec, 0);
    if (p && !d->out) av_log(NULL, AV_LOG_INFO, "video engine: %dx%d, stride %d, offsets %d %d %d %d\n",
                             p->nWidth, p->nHeight, p->nLineStride, p->nLeftOffset, p->nTopOffset, p->nRightOffset, p->nBottomOffset);
    if (p) { d->in_seen = d->in; d->waited = 0; }
    if (p && direct_picture(d, p, f)) { d->out++; return 1; }
    if (p) { int r = copy_picture(d, p, f); ReturnPicture(d->dec, p); d->out++; return r < 0 ? r : 1; }
    int r = DecodeVideoStream(d->dec, eos, 0, 0, 0);
    if (r < 0 || r == R_RESCHANGE) { d->failed = 1; return AVERROR_EXTERNAL; }
    if (r == R_NOBS) return 0;
  }
  return 0;
}

// --- the FFmpeg decoder -----------------------------------------------------------------------------------------
typedef struct {
  HwDec *hw;
  AVCodecContext *sw;      // software decoder, once the engine has given up on this file
  AVCodecParameters *par;
  AVRational tb;
  double fps;
  AVPacket *pkt;
  int eof, sw_drain, drained;
  AVPacket *gop[300];      // the packets since the last keyframe: software can only start from one
  int ngop, replayed;      // ngop -1: more than fit, so software waits for the next keyframe
  int64_t shown;           // the last picture the engine gave out: the replay skips up to there
} CedarCtx;

static void gop_clear(CedarCtx *c) {
  for (int i = 0; i < c->ngop; i++) av_packet_free(&c->gop[i]);
  c->ngop = c->replayed = 0;
}
static void gop_add(CedarCtx *c) {
  if (c->pkt->flags & AV_PKT_FLAG_KEY) gop_clear(c);
  if (c->ngop < 0) return;
  if (c->ngop == FF_ARRAY_ELEMS(c->gop) || !(c->gop[c->ngop] = av_packet_clone(c->pkt))) { gop_clear(c); c->ngop = -1; return; }
  c->ngop++;
}

static int start_hw(AVCodecContext *avctx) {
  CedarCtx *c = avctx->priv_data;
  c->hw = hw_open(c->par, c->tb, c->fps);
  return c->hw ? 0 : AVERROR(ENOSYS);
}

static int start_sw(AVCodecContext *avctx) {
  CedarCtx *c = avctx->priv_data;
  hw_close(c->hw); c->hw = NULL;
  if (c->ngop > 0) av_packet_unref(c->pkt);   // it is the last one kept
  int64_t last = AV_NOPTS_VALUE;
  for (int i = 0; i < c->ngop; i++) last = FFMAX(last, c->gop[i]->pts);   // AV_NOPTS_VALUE is the lowest there is
  if (c->shown > last) c->shown = AV_NOPTS_VALUE;   // the times began again since: nothing here was shown yet
  const AVCodec *dec = avcodec_find_decoder_by_name(avctx->codec_id == AV_CODEC_ID_HEVC ? "hevc" : "h264");
  if (!dec || !(c->sw = avcodec_alloc_context3(dec))) return AVERROR(ENOMEM);
  int r = avcodec_parameters_to_context(c->sw, c->par);
  c->sw->pkt_timebase = avctx->pkt_timebase;
  c->sw->thread_count = 4;
  c->sw->flags2 |= AV_CODEC_FLAG2_FAST;
  c->sw->skip_loop_filter = AVDISCARD_NONKEY;
  av_log(avctx, AV_LOG_WARNING, "video engine gave up: decoding in software from here\n");
  if (r >= 0) r = avcodec_open2(c->sw, dec, NULL);
  if (r < 0) avcodec_free_context(&c->sw);
  return r;
}

static av_cold int cedar_init(AVCodecContext *avctx) {
  CedarCtx *c = avctx->priv_data;
  c->pkt = av_packet_alloc();
  c->par = avcodec_parameters_alloc();
  if (!c->pkt || !c->par) return AVERROR(ENOMEM);
  if (avcodec_parameters_from_context(c->par, avctx) < 0) return AVERROR(ENOMEM);
  c->tb = avctx->pkt_timebase.num > 0 ? avctx->pkt_timebase : (AVRational){ 1, 1000000 };
  c->fps = avctx->framerate.num > 0 ? av_q2d(avctx->framerate) : 0;
  avctx->pix_fmt = AV_PIX_FMT_YUV420P;
  c->shown = AV_NOPTS_VALUE;
  int r = start_hw(avctx);
  if (r < 0) av_log(avctx, AV_LOG_WARNING, "video engine not available for this stream\n");
  return r;   // failing here lets mpv use the normal decoder
}

static int sw_receive(AVCodecContext *avctx, AVFrame *frame) {
  CedarCtx *c = avctx->priv_data;
  for (;;) {
    int r = avcodec_receive_frame(c->sw, frame);
    if (r == 0 && c->shown != AV_NOPTS_VALUE && frame->pts != AV_NOPTS_VALUE) {
      if (frame->pts <= c->shown) { av_frame_unref(frame); continue; }
      c->shown = AV_NOPTS_VALUE;   // past what was shown: from here all of them, also when the times begin again
    }
    if (r != AVERROR(EAGAIN)) return r;
    if (c->replayed < c->ngop) {
      if (avcodec_send_packet(c->sw, c->gop[c->replayed]) != AVERROR(EAGAIN)) c->replayed++;
      continue;
    }
    if (c->ngop) gop_clear(c);
    if (c->eof) {
      if (c->sw_drain) return AVERROR_EOF;
      c->sw_drain = 1; avcodec_send_packet(c->sw, NULL); continue;
    }
    if (!c->pkt->size) {
      r = ff_decode_get_packet(avctx, c->pkt);
      if (r == AVERROR_EOF) { c->eof = 1; continue; }
      if (r < 0) return r;
    }
    r = avcodec_send_packet(c->sw, c->pkt);
    if (r != AVERROR(EAGAIN)) av_packet_unref(c->pkt);
  }
}

static int cedar_receive_frame(AVCodecContext *avctx, AVFrame *frame) {
  CedarCtx *c = avctx->priv_data;
  if (c->sw) return sw_receive(avctx, frame);
  if (!c->hw) return AVERROR_EXTERNAL;   // neither could be opened, the last time one was needed
  for (int spins = 0; ; spins++) {
    int r = hw_receive(c->hw, frame, c->eof && v12 && !c->hw->tmp->size);   // tmp: a packet still to be sent
    if (r > 0) {
      c->drained = 0;
      frame->pts = frame->pts < 0 ? AV_NOPTS_VALUE : av_rescale_q(frame->pts, (AVRational){ 1, 1000000 }, c->tb);
      c->shown = frame->pts;
      frame->pkt_dts = AV_NOPTS_VALUE;
      frame->sample_aspect_ratio = avctx->sample_aspect_ratio;
      return 0;
    }
    if (r < 0 || spins > 2000) { av_frame_unref(frame); if ((r = start_sw(avctx)) < 0) return r; return sw_receive(avctx, frame); }
    // It works on its own time, and small packets go in faster than pictures come out: with this many in, give it time.
    if (c->hw->in - c->hw->in_seen > 120) { usleep(2000); c->hw->waited += 2; continue; }
    if (c->eof) {   // 1.2 gives out its last pictures when told it's the end; on 1.3 (not tried there) they may be lost
      if (!v12 || ++c->drained > 20) return AVERROR_EOF;
      if (c->hw->tmp->size && submit(c->hw, c->hw->tmp) == 0) av_packet_unref(c->hw->tmp);
      usleep(1000);
      continue;
    }
    if (!c->pkt->size) {
      r = ff_decode_get_packet(avctx, c->pkt);
      if (r == AVERROR_EOF) { c->eof = 1; continue; }
      if (r < 0) return r;   // EAGAIN: mpv sends more
      gop_add(c);
    }
    r = hw_send(c->hw, c->pkt);
    if (r == AVERROR(EAGAIN)) { if (spins > 200) usleep(1000); continue; }   // full: take pictures first
    av_packet_unref(c->pkt);
    if (r < 0) { if ((r = start_sw(avctx)) < 0) return r; return sw_receive(avctx, frame); }
  }
}

static void cedar_flush(AVCodecContext *avctx) {   // after a seek: start over (the engine has no reset we trust)
  CedarCtx *c = avctx->priv_data;
  av_packet_unref(c->pkt); gop_clear(c);
  c->eof = c->sw_drain = c->drained = 0; c->shown = AV_NOPTS_VALUE;
  if (c->sw) { avcodec_flush_buffers(c->sw); return; }
  hw_close(c->hw); c->hw = NULL;
  if (start_hw(avctx) < 0) start_sw(avctx);
}

static av_cold int cedar_close(AVCodecContext *avctx) {
  CedarCtx *c = avctx->priv_data;
  hw_close(c->hw); c->hw = NULL;
  avcodec_free_context(&c->sw);
  av_packet_free(&c->pkt); gop_clear(c);
  avcodec_parameters_free(&c->par);
  return 0;
}

#define CEDAR_DEC(NAME, LONG, ID) \
  const FFCodec ff_##NAME##_cedar_decoder = { \
    .p.name = #NAME "_cedar", .p.long_name = NULL_IF_CONFIG_SMALL("Allwinner video engine " LONG), \
    .p.type = AVMEDIA_TYPE_VIDEO, .p.id = ID, .priv_data_size = sizeof(CedarCtx), \
    .init = cedar_init, FF_CODEC_RECEIVE_FRAME_CB(cedar_receive_frame), .flush = cedar_flush, .close = cedar_close, \
    .p.capabilities = AV_CODEC_CAP_DELAY | AV_CODEC_CAP_AVOID_PROBING, .caps_internal = FF_CODEC_CAP_INIT_CLEANUP, \
  };
CEDAR_DEC(h264, "H.264", AV_CODEC_ID_H264)
CEDAR_DEC(hevc, "HEVC", AV_CODEC_ID_HEVC)
