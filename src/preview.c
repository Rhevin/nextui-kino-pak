// Pictures for scrubbing: what the film shows at the time the knob is on, made on a thread of its own so the
// controls never wait. A quarter of a second after the knob stops, the thread jumps to that time in the film (an SD
// card file, or a Jellyfin film's original over HTTP) and decodes the keyframe there; only keyframes are decoded, so
// one picture costs one frame's work. The film stays open between pictures. When the Jellyfin server has made
// trickplay pictures for the film, the picture is cut out of its tile sheet instead (one sheet in memory).
// Films bigger than 1080p get no pictures: one frame of them is too slow on these CPUs.
#include "kino.h"
#include "jellyfin.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PV_W 320          // the picture's width; its height follows the film's shape
#define PV_SETTLE_MS 250  // the knob still this long before a picture is made

static SDL_Thread *th;
static SDL_mutex *mx;
static SDL_cond *cv;
static volatile int quitting;
// asked for (main thread), under mx
static char want_src[1400], want_id[40];
static double want_t;
static Uint32 want_at, want_gen;
// made (thread), under mx: handed to the main thread by preview_texture
static uint8_t *out_rgb;
static int out_w, out_h;
static double out_t;
static Uint32 out_gen, out_for;   // out_for: the want_gen it answers

// The thread's own: the open film, and the last trickplay sheet
static char open_src[1400];
static AVFormatContext *fc;
static AVCodecContext *cc;
static int vs = -1, src_bad;
static char sheet_url[1400];
static uint8_t *sheet; static int sheet_w, sheet_h;

static void close_film(void) {
  avcodec_free_context(&cc);
  avformat_close_input(&fc);
  vs = -1; open_src[0] = 0;
}

static AVDictionary *net_opts(const char *src) {
  AVDictionary *o = NULL;
  if (!strncmp(src, "http", 4)) {
    char h[700]; jf_auth_headers(h, sizeof h);
    av_dict_set(&o, "headers", h, 0);
    av_dict_set(&o, "timeout", "8000000", 0);
  }
  return o;
}

static int give_up(void *u) { (void)u; return quitting; }   // Kino is closing: don't wait for the server
static AVFormatContext *context(void) {
  AVFormatContext *f = avformat_alloc_context();
  if (f) f->interrupt_callback.callback = give_up;
  return f;
}

static int open_film(const char *src) {
  if (!strcmp(src, open_src)) return !src_bad;
  close_film(); src_bad = 1;
  snprintf(open_src, sizeof open_src, "%s", src);
  if (!(fc = context())) return 0;
  AVDictionary *o = net_opts(src);
  int r = avformat_open_input(&fc, src, NULL, &o);
  av_dict_free(&o);
  if (r < 0) return 0;
  const AVCodec *dec = NULL;
  if (avformat_find_stream_info(fc, NULL) < 0 || (vs = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, -1, -1, &dec, 0)) < 0 || !dec)
    return 0;
  AVCodecParameters *par = fc->streams[vs]->codecpar;
  if ((long)par->width * par->height > 1920L * 1088) return 0;   // 4K: a frame takes seconds here
  cc = avcodec_alloc_context3(dec);
  avcodec_parameters_to_context(cc, par);
  cc->thread_count = 2; cc->thread_type = FF_THREAD_SLICE;   // frame threads would hold the one frame back
  cc->skip_frame = AVDISCARD_NONKEY;   // keyframes only: the one after the jump is all we want
  if (avcodec_open2(cc, dec, NULL) < 0) return 0;
  src_bad = 0;
  return 1;
}

// src (any pixel format, w x h, sar) scaled to PV_W wide, its shape kept
static uint8_t *scale(const uint8_t *const *data, const int *ls, int fmt, int w, int h, double sar, int *ow, int *oh) {
  int th_ = (int)(PV_W * h / (w * (sar > 0 ? sar : 1)) + .5);
  if (th_ < 90) th_ = 90;
  if (th_ > 240) th_ = 240;
  struct SwsContext *s = sws_getContext(w, h, fmt, PV_W, th_, AV_PIX_FMT_RGB24, SWS_BILINEAR, NULL, NULL, NULL);
  if (!s) return NULL;
  uint8_t *rgb = malloc((size_t)PV_W * th_ * 3);
  uint8_t *dst[4] = { rgb }; int dls[4] = { PV_W * 3 };
  sws_scale(s, data, ls, 0, h, dst, dls);
  sws_freeContext(s);
  *ow = PV_W; *oh = th_;
  return rgb;
}

static uint8_t *from_film(const char *src, double t, int *w, int *h, double *got_t) {
  if (!open_film(src)) return NULL;
  AVStream *st = fc->streams[vs];
  int64_t ts = (int64_t)(t / av_q2d(st->time_base));
  if (st->start_time != AV_NOPTS_VALUE) ts += st->start_time;
  if (av_seek_frame(fc, vs, ts, AVSEEK_FLAG_BACKWARD) < 0) return NULL;
  avcodec_flush_buffers(cc);
  AVPacket *pkt = av_packet_alloc(); AVFrame *f = av_frame_alloc();
  int got = 0;
  for (int n = 0; n < 600 && !got && av_read_frame(fc, pkt) >= 0; n++) {
    if (pkt->stream_index == vs && avcodec_send_packet(cc, pkt) >= 0 && avcodec_receive_frame(cc, f) == 0) got = 1;
    av_packet_unref(pkt);
  }
  if (!got) { avcodec_send_packet(cc, NULL); got = avcodec_receive_frame(cc, f) == 0; }   // the end of the file: drain
  uint8_t *rgb = NULL;
  if (got) {
    double sar = f->sample_aspect_ratio.num > 0 ? av_q2d(f->sample_aspect_ratio) : 1;
    rgb = scale((const uint8_t *const *)f->data, f->linesize, f->format, f->width, f->height, sar, w, h);
    int64_t pts = f->best_effort_timestamp;
    *got_t = pts == AV_NOPTS_VALUE ? t : (pts - (st->start_time != AV_NOPTS_VALUE ? st->start_time : 0)) * av_q2d(st->time_base);
  }
  av_frame_free(&f); av_packet_free(&pkt);
  return rgb;
}

static int load_sheet(const char *url) {   // the whole tile sheet as RGB24
  if (!strcmp(url, sheet_url)) return sheet != NULL;
  free(sheet); sheet = NULL; snprintf(sheet_url, sizeof sheet_url, "%s", url);
  AVFormatContext *f = context();
  if (!f) return 0;
  AVDictionary *o = net_opts(url);
  int r = avformat_open_input(&f, url, NULL, &o);
  av_dict_free(&o);
  if (r < 0) return 0;
  const AVCodec *dec = NULL;
  int s = avformat_find_stream_info(f, NULL) < 0 ? -1 : av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, &dec, 0);
  AVCodecContext *c = s >= 0 && dec ? avcodec_alloc_context3(dec) : NULL;
  if (c) avcodec_parameters_to_context(c, f->streams[s]->codecpar);
  if (c && avcodec_open2(c, dec, NULL) == 0) {
    AVPacket *pkt = av_packet_alloc(); AVFrame *fr = av_frame_alloc();
    int got = 0;
    for (int n = 0; n < 8 && !got && av_read_frame(f, pkt) >= 0; n++) {
      if (pkt->stream_index == s && avcodec_send_packet(c, pkt) >= 0 && avcodec_receive_frame(c, fr) == 0) got = 1;
      av_packet_unref(pkt);
    }
    if (!got) { avcodec_send_packet(c, NULL); got = avcodec_receive_frame(c, fr) == 0; }
    if (got) {
      struct SwsContext *sw = sws_getContext(fr->width, fr->height, fr->format, fr->width, fr->height, AV_PIX_FMT_RGB24,
                                             SWS_POINT, NULL, NULL, NULL);
      if (sw) {
        sheet = malloc((size_t)fr->width * fr->height * 3);
        uint8_t *dst[4] = { sheet }; int dls[4] = { fr->width * 3 };
        sws_scale(sw, (const uint8_t *const *)fr->data, fr->linesize, 0, fr->height, dst, dls);
        sws_freeContext(sw);
        sheet_w = fr->width; sheet_h = fr->height;
      }
    }
    av_frame_free(&fr); av_packet_free(&pkt);
  }
  avcodec_free_context(&c);
  avformat_close_input(&f);
  return sheet != NULL;
}

static uint8_t *from_trickplay(const char *id, double t, int *w, int *h, double *got_t) {
  char url[1400]; int x, y, cw, ch; double at;
  if (!jf_trickplay(id, t, url, sizeof url, &x, &y, &cw, &ch, &at) || !load_sheet(url)) return NULL;
  if (x + cw > sheet_w || y + ch > sheet_h) return NULL;   // the last sheet can be short
  const uint8_t *data[4] = { sheet + ((size_t)y * sheet_w + x) * 3 };
  int ls[4] = { sheet_w * 3 };
  *got_t = at;
  return scale(data, ls, AV_PIX_FMT_RGB24, cw, ch, 1, w, h);
}

static int worker(void *u) {
  (void)u;
  SDL_LockMutex(mx);
  while (!quitting) {
    if (!want_src[0] && (fc || sheet)) {   // nothing playing: let go of the film (a file, or the server's connection)
      SDL_UnlockMutex(mx);
      close_film(); free(sheet); sheet = NULL; sheet_url[0] = 0;
      SDL_LockMutex(mx);
      continue;
    }
    if (want_gen == out_for || !want_src[0]) { SDL_CondWaitTimeout(cv, mx, 1000); continue; }
    Uint32 still = SDL_GetTicks() - want_at;
    if (still < PV_SETTLE_MS) { SDL_CondWaitTimeout(cv, mx, PV_SETTLE_MS - still); continue; }   // still moving
    char src[1400], id[40]; double t = want_t; Uint32 gen = want_gen;
    snprintf(src, sizeof src, "%s", want_src); snprintf(id, sizeof id, "%s", want_id);
    SDL_UnlockMutex(mx);

    int w = 0, h = 0; double got_t = t;
    uint8_t *rgb = id[0] ? from_trickplay(id, t, &w, &h, &got_t) : NULL;
    if (!rgb) rgb = from_film(src, t, &w, &h, &got_t);
    if (getenv("KINO_PREVIEW_LOG")) fprintf(stderr, "preview %.1f s: %s (%.1f s)\n", t, rgb ? "made" : "none", got_t);

    SDL_LockMutex(mx);
    out_for = gen;
    if (rgb && !strcmp(src, want_src)) { free(out_rgb); out_rgb = rgb; out_w = w; out_h = h; out_t = got_t; out_gen++; }
    else free(rgb);
  }
  SDL_UnlockMutex(mx);
  close_film(); free(sheet); sheet = NULL;
  return 0;
}

void preview_start(void) {
  mx = SDL_CreateMutex(); cv = SDL_CreateCond();
  th = SDL_CreateThread(worker, "preview", NULL);
}

void preview_stop(void) {
  if (!th) return;
  SDL_LockMutex(mx); quitting = 1; SDL_CondSignal(cv); SDL_UnlockMutex(mx);
  SDL_WaitThread(th, NULL); th = NULL;
}

void preview_source(const char *src, const char *jf_item_id) {
  if (!th) return;
  SDL_LockMutex(mx);
  if (strcmp(src, want_src)) {   // another film: nothing of the last one shows
    snprintf(want_src, sizeof want_src, "%s", src);
    free(out_rgb); out_rgb = NULL; out_gen++; out_for = want_gen;
  }
  snprintf(want_id, sizeof want_id, "%s", jf_item_id ? jf_item_id : "");
  SDL_UnlockMutex(mx);
}

void preview_want(double t) {
  if (!th) return;
  SDL_LockMutex(mx);
  want_t = t < 0 ? 0 : t; want_at = SDL_GetTicks(); want_gen++;
  SDL_CondSignal(cv);
  SDL_UnlockMutex(mx);
}

int preview_texture(SDL_Renderer *r, SDL_Texture **tex, int *w, int *h, double *t, int *fresh) {
  static Uint32 shown = 0;
  static int tw, tht;
  static double tt;
  if (!th) return 0;
  SDL_LockMutex(mx);
  if (out_gen != shown) {
    shown = out_gen;
    if (out_rgb) {
      if (!*tex || tw != out_w || tht != out_h) {
        if (*tex) SDL_DestroyTexture(*tex);
        *tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, out_w, out_h);
        tw = out_w; tht = out_h;
      }
      if (*tex) SDL_UpdateTexture(*tex, NULL, out_rgb, out_w * 3);
      tt = out_t;
    } else { tw = tht = 0; }
  }
  *fresh = out_for == want_gen;   // nothing newer asked for: the picture is for where the knob is
  SDL_UnlockMutex(mx);
  *w = tw; *h = tht; *t = tt;
  return *tex && tw > 0;
}
