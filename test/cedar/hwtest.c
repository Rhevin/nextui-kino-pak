// Tests Kino's own decoder (src/cedar/cedardec.c, inside libavcodec.a) on a device, without mpv or the screen.
//   hwtest check FILE        every picture against FFmpeg's software decoder
//   hwtest seek FILE N       N jumps: the first pictures after each against software
//   hwtest reopen FILE N     open, decode, close while pictures are still held, N times: what stays behind
//   hwtest switch A B N      two files in turn
//   hwtest damage FILE SEED  broken, cut and missing packets: must neither hang nor crash
//   hwtest busy FILE         a second decoder while the first has the engine: must be refused, not wait forever
//   hwtest speed FILE [sw]   as fast as it goes; CPU per picture
// Lines starting with "T " are results. DEC=<decoder> instead of the engine's: to try this program itself. Run by device.sh.
#define _GNU_SOURCE
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
extern atomic_int cedar_direct;
int cedar_dmabuf(const void *y, unsigned *serial, unsigned *id);

static int gave_up, refused;
static void on_log(void *c, int level, const char *f, va_list a) {
  char s[500]; (void)c; if (level > AV_LOG_INFO) return;
  vsnprintf(s, sizeof s, f, a);
  if (strstr(s, "gave up")) gave_up++;
  if (strstr(s, "not available")) refused++;
  static int n; if (strstr(s, "video engine") && n++ < 12) printf("T   log: %s", s);
}
static double now(clockid_t c) { struct timespec t; clock_gettime(c, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void hang(int s) { (void)s; static const char m[] = "T RESULT FAIL stuck\n"; if (write(1, m, sizeof m - 1)) {} _exit(3); }
static long irqs(void) {   // how often the video engine has said "done": only the hardware does that
  FILE *f = fopen("/proc/interrupts", "r"); char l[600]; long n = 0; if (!f) return -1;
  while (fgets(l, sizeof l, f)) if (strstr(l, "cedar") || strstr(l, "-ve")) { char *p = strchr(l, ':'), *e; for (p = p ? p + 1 : l; ; p = e) { long v = strtol(p, &e, 10); if (e == p) break; n += v; } }
  fclose(f); return n;
}
static int fds(void) { int n = 0; DIR *d = opendir("/proc/self/fd"); while (d && readdir(d)) n++; if (d) closedir(d); return n; }
static long mem_free(void) { FILE *f = fopen("/proc/meminfo", "r"); char l[200]; long v = 0; while (f && fgets(l, sizeof l, f)) if (sscanf(l, "MemAvailable: %ld", &v) == 1) break; if (f) fclose(f); return v; }

typedef struct { AVFormatContext *f; AVCodecContext *c; AVPacket *p; int v, eof; unsigned rnd; int damage, hit, errors; } Src;
static void src_close(Src *s) { avcodec_free_context(&s->c); avformat_close_input(&s->f); av_packet_free(&s->p); }
static int src_open(Src *s, const char *file, int hw) {
  memset(s, 0, sizeof *s); s->p = av_packet_alloc();
  if (avformat_open_input(&s->f, file, NULL, NULL) < 0 || avformat_find_stream_info(s->f, NULL) < 0) { printf("T RESULT FAIL cannot open %s\n", file); return -1; }
  s->v = av_find_best_stream(s->f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0); if (s->v < 0) return -1;
  AVStream *st = s->f->streams[s->v]; int h265 = st->codecpar->codec_id == AV_CODEC_ID_HEVC;
  const char *n = hw ? getenv("DEC") : NULL; if (!n) n = hw ? h265 ? "hevc_cedar" : "h264_cedar" : h265 ? "hevc" : "h264";
  const AVCodec *d = avcodec_find_decoder_by_name(n); if (!d || !(s->c = avcodec_alloc_context3(d))) return -1;
  avcodec_parameters_to_context(s->c, st->codecpar); s->c->pkt_timebase = st->time_base; s->c->framerate = st->avg_frame_rate; s->c->thread_count = 4;
  if (getenv("CORRUPT")) s->c->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT;   // software otherwise hides damaged pictures, up to the next keyframe
  return avcodec_open2(s->c, d, NULL);
}
static unsigned rnd(Src *s) { return s->rnd = s->rnd * 1103515245u + 12345u, s->rnd >> 8; }
static int next(Src *s, AVFrame *f) {   // 1 a picture, 0 the end, <0 an error
  for (;;) {
    int r = avcodec_receive_frame(s->c, f);
    if (r == 0) return 1;
    if (r == AVERROR_EOF) return 0;
    if (r != AVERROR(EAGAIN)) { if (!s->damage || ++s->errors > 5000) return r; continue; }
    if (s->eof) return 0;
    while ((r = av_read_frame(s->f, s->p)) >= 0 && s->p->stream_index != s->v) av_packet_unref(s->p);
    if (r < 0) { s->eof = 1; avcodec_send_packet(s->c, NULL); continue; }
    if (s->damage && !(s->p->flags & AV_PKT_FLAG_KEY)) {
      unsigned k = rnd(s) % 100;
      if (k < 1) { av_packet_unref(s->p); s->hit++; continue; }
      if (k < 4) { av_shrink_packet(s->p, s->p->size / 2 + 1); s->hit++; }
      else if (k < 7 && av_packet_make_writable(s->p) >= 0) { for (int i = 0; i < 16; i++) s->p->data[rnd(s) % s->p->size] = rnd(s); s->hit++; }
    }
    r = avcodec_send_packet(s->c, s->p); av_packet_unref(s->p);
    if (r < 0 && r != AVERROR(EAGAIN) && !s->damage) return r;
  }
}

// how a picture differs from software's: exact[0] the same (10-bit: rounded), exact[1] 10-bit with the last two bits cut off
typedef struct { int n, exact[2], max; double sum; } Diff;
static int ten(int fmt) { return fmt == AV_PIX_FMT_YUV420P10; }
static void compare(Diff *d, const AVFrame *h, const AVFrame *s) {
  int half = h->width * 2 <= s->width + 1, bits = ten(s->format), hbits = ten(h->format), same[2] = { 1, 1 }, top = 0; double sum = 0; long cnt = 0;
  for (int p = 0; p < 3; p++) {
    int w = p ? h->width / 2 : h->width, y1 = p ? h->height / 2 : h->height;
    for (int y = 0; y < y1; y++) {
      const uint8_t *a = h->data[p] + y * h->linesize[p];
      #define AT(X, Y) (bits ? ((const uint16_t *)(s->data[p] + (Y) * s->linesize[p]))[X] : s->data[p][(Y) * s->linesize[p] + (X)])
      for (int x = 0; x < w; x++) {
        int v = half ? (AT(2 * x, 2 * y) + AT(2 * x + 1, 2 * y) + AT(2 * x, 2 * y + 1) + AT(2 * x + 1, 2 * y + 1) + 2) >> 2 : AT(x, y);
        int got = hbits ? ((const uint16_t *)a)[x] : a[x], cut = bits && !hbits ? v >> 2 : v; if (bits && !hbits) v = FFMIN(255, (v + 2) >> 2);
        if (got != v) same[0] = 0;
        if (got != cut) same[1] = 0;
        int e = abs(got - v); if (e > top) top = e; sum += e; cnt++;
      }
    }
  }
  d->n++; d->exact[0] += same[0]; d->exact[1] += same[1]; if (top > d->max) d->max = top; d->sum += sum / cnt;
}
static void tell(const char *what, Diff *d) { printf("T   %s: %d compared, %d identical, %d identical with the low bits cut, mean difference %.3f, largest %d\n", what, d->n, d->exact[0], d->exact[1], d->n ? d->sum / d->n : 0, d->max); }

static int check(const char *file) {
  Src h, s; if (src_open(&s, file, 0) < 0) return 1;
  long i0 = irqs(); int r = src_open(&h, file, 1);
  if (r < 0) { printf("T RESULT REFUSED by the engine: software plays it (%s)\n", av_err2str(r)); src_close(&s); return 0; }
  AVFrame *a = av_frame_alloc(), *b = av_frame_alloc(); Diff d = { 0 }; int nh = 0, ns = 0, extra = 0, missing = 0, direct = 0, have = 0; unsigned x, y; int64_t last = INT64_MIN; int back = 0;
  while ((r = next(&h, a)) > 0) {
    if (!nh) printf("T   picture %dx%d of %dx%d, software gives %s\n", a->width, a->height, s.c->width, s.c->height, av_get_pix_fmt_name(s.c->pix_fmt));
    nh++; if (cedar_dmabuf(a->data[0], &x, &y) >= 0) direct++;
    if (a->pts != AV_NOPTS_VALUE) { if (a->pts <= last) back++; last = a->pts; }
    while (!have || b->pts < a->pts) { if (have) missing++; have = next(&s, b) > 0; if (!have) break; ns++; }
    if (have && b->pts == a->pts) { compare(&d, a, b); have = 0; } else extra++;
  }
  if (have) missing++;
  while (next(&s, b) > 0) { ns++; missing++; }
  long i1 = irqs();
  printf("T   engine %d pictures (%d as dma-buf), software %d; missing %d, extra %d, out of order %d; engine interrupts %ld; gave up %d\n", nh, direct, ns, missing, extra, back, i1 - i0, gave_up);
  tell("pictures", &d);
  int full = d.n && (d.exact[0] == d.n || d.exact[1] == d.n);
  printf("T RESULT %s %s\n", r < 0 ? "FAIL" : gave_up ? "FELL BACK to software;" : missing || extra || back ? "CHECK" : "PASS", full ? "identical" : d.n && d.sum / d.n < 1.5 ? "close" : "DIFFERENT PICTURES");
  av_frame_free(&a); av_frame_free(&b); src_close(&h); src_close(&s); return 0;
}
static int seek(const char *file, int n) {
  Src h, s; if (src_open(&s, file, 0) < 0 || src_open(&h, file, 1) < 0) { puts("T RESULT REFUSED"); return 1; }
  AVFrame *a = av_frame_alloc(), *b = av_frame_alloc(); Diff d = { 0 }; int none = 0, late = 0; double t = 0; h.rnd = 7;
  double len = h.f->duration / 1e6;
  for (int i = 0; i < n; i++) {
    int64_t to = (int64_t)(rnd(&h) % 1000 / 1000. * len * .95 * 1e6);
    Src *q[2] = { &h, &s }; for (int k = 0; k < 2; k++) { av_seek_frame(q[k]->f, -1, to, AVSEEK_FLAG_BACKWARD); q[k]->eof = 0; }
    avcodec_flush_buffers(s.c); double t0 = now(CLOCK_MONOTONIC); avcodec_flush_buffers(h.c);
    if (next(&h, a) <= 0) { none++; continue; }
    t += now(CLOCK_MONOTONIC) - t0;
    int have = next(&s, b) > 0;
    for (int k = 0; k < 8 && have; k++) {
      while (have && b->pts < a->pts) have = next(&s, b) > 0;
      if (have && b->pts == a->pts) compare(&d, a, b); else late++;
      if (next(&h, a) <= 0) break;
    }
  }
  printf("T   %d jumps, %d without a picture, %d pictures software doesn't give, first picture after %.0f ms; gave up %d\n", n, none, late, n > none ? 1000 * t / (n - none) : 0, gave_up);
  tell("after jumps", &d);
  printf("T RESULT %s\n", none || gave_up ? "FAIL" : late || (d.exact[0] != d.n && d.exact[1] != d.n && d.sum / (d.n ? d.n : 1) > 1.5) ? "CHECK" : "PASS");
  av_frame_free(&a); av_frame_free(&b); src_close(&h); src_close(&s); return 0;
}
static uint64_t sum_of(const AVFrame *f) { uint64_t x = 1469598103934665603ull; for (int y = 0; y < f->height; y++) for (int i = 0; i < f->width; i += 4) x = (x ^ f->data[0][y * f->linesize[0] + i]) * 1099511628211ull; return x; }
static int reopen(const char *one, const char *two, int n) {
  int fd5 = 0, bad = 0, refusals = 0; long m5 = 0, i0 = irqs();
  for (int i = 0; i < n; i++) {
    Src h; if (src_open(&h, i & 1 ? two : one, 1) < 0) { refusals++; continue; }
    AVFrame *keep[3] = { av_frame_alloc(), av_frame_alloc(), av_frame_alloc() }; uint64_t was[3] = { 0 };
    for (int k = 0; k < 9; k++) { AVFrame *f = keep[k % 3]; av_frame_unref(f); if (next(&h, f) <= 0) break; }
    for (int k = 0; k < 3; k++) if (keep[k]->buf[0]) was[k] = sum_of(keep[k]); else bad++;
    src_close(&h);   // the screen still shows them
    for (int k = 0; k < 3; k++) { if (keep[k]->buf[0] && sum_of(keep[k]) != was[k]) bad++; av_frame_free(&keep[k]); }
    if (i == 5) { fd5 = fds(); m5 = mem_free(); }
  }
  int fd = fds(); long m = mem_free();
  printf("T   opened %d times, %d refused, %d pictures missing or changed after closing; open files %d -> %d, free memory %ld -> %ld MB; engine interrupts %ld; gave up %d\n", n, refusals, bad, fd5, fd, m5 / 1024, m / 1024, irqs() - i0, gave_up);
  printf("T RESULT %s\n", bad || refusals || gave_up || (n > 6 && (fd > fd5 || m < m5 - 30000)) ? "FAIL" : "PASS"); return 0;
}
static int damage(const char *file, unsigned seed) {
  Src h; if (src_open(&h, file, 1) < 0) { puts("T RESULT REFUSED"); return 1; }
  h.damage = 1; h.rnd = seed; AVFrame *a = av_frame_alloc(); int n = 0, r; double t0 = now(CLOCK_MONOTONIC);
  while ((r = next(&h, a)) > 0) n++;
  printf("T   %d packets hurt, %d pictures of %lld, %.1f s, end %d; gave up %d\n", h.hit, n, (long long)h.f->streams[h.v]->nb_frames, now(CLOCK_MONOTONIC) - t0, r, gave_up);
  av_frame_free(&a); src_close(&h); printf("T RESULT %s\n", n > 20 ? "PASS" : "FAIL"); return 0;
}
static int busy(const char *file) {
  Src a, b; if (src_open(&a, file, 1) < 0) { puts("T RESULT REFUSED"); return 1; }
  double t0 = now(CLOCK_MONOTONIC); int r = src_open(&b, file, 1); double t = now(CLOCK_MONOTONIC) - t0; src_close(&b);
  AVFrame *f = av_frame_alloc(); int n = 0; while (n < 50 && next(&a, f) > 0) n++; av_frame_free(&f); src_close(&a);
  int again = src_open(&b, file, 1); src_close(&b);
  printf("T   second decoder %s after %.1f s, the first went on for %d pictures, a new one after it %s\n", r < 0 ? "refused" : "OPENED", t, n, again < 0 ? "REFUSED" : "opens");
  printf("T RESULT %s\n", r < 0 && t < 2 && n == 50 && again >= 0 ? "PASS" : "FAIL"); return 0;
}
static int speed(const char *file, int hw) {
  Src h; if (src_open(&h, file, hw) < 0) { puts("T RESULT REFUSED"); return 1; }
  AVFrame *a = av_frame_alloc(); int n = 0; long i0 = irqs(), m0 = mem_free(), low = m0; double t0 = now(CLOCK_MONOTONIC), c0 = now(CLOCK_PROCESS_CPUTIME_ID);
  while (next(&h, a) > 0) { if (++n % 50 == 0) { long m = mem_free(); if (m < low) low = m; } }
  double t = now(CLOCK_MONOTONIC) - t0, c = now(CLOCK_PROCESS_CPUTIME_ID) - c0;
  if (n) printf("T   %s: %d pictures, %.1f fps, CPU %.2f ms a picture (%.1f%% of one core at 24 fps), memory %ld MB, engine interrupts %ld; gave up %d\n",
                hw ? "engine" : "software", n, n / t, 1000 * c / n, 100 * c / n * 24, (m0 - low) / 1024, irqs() - i0, gave_up);
  void *(*ops)(void) = (void *(*)(void))dlsym(RTLD_DEFAULT, "MemAdapterGetOpsS");
  src_close(&h); src_open(&h, file, hw);
  if (hw && ops && next(&h, a) > 0) {   // what the cache flush for every picture costs (CedarC 1.2's table: the sixth function)
    void (*flush)(void *, int) = ((void (**)(void *, int))ops())[5]; int size = a->linesize[0] * a->height * 3 / 2;
    unsigned s, id; if (cedar_dmabuf(a->data[0], &s, &id) >= 0) { t0 = now(CLOCK_MONOTONIC); for (int i = 0; i < 100; i++) flush(a->data[0], size); printf("T   cache flush %.3f ms a picture\n", 10 * (now(CLOCK_MONOTONIC) - t0)); }
  }
  av_frame_free(&a); src_close(&h); printf("T RESULT %s\n", n ? "DONE" : "FAIL"); return 0;
}
int main(int c, char **v) {
  setvbuf(stdout, NULL, _IOLBF, 0); signal(SIGALRM, hang); alarm(getenv("LIMIT") ? atoi(getenv("LIMIT")) : 100);
  av_log_set_callback(on_log); const char *d = getenv("DIRECT"); atomic_store(&cedar_direct, !(d && *d == '0'));
  int r = 2; const char *w = c > 2 ? v[1] : "";
  if (!strcmp(w, "check")) r = check(v[2]);
  else if (!strcmp(w, "seek") && c > 3) r = seek(v[2], atoi(v[3]));
  else if (!strcmp(w, "reopen") && c > 3) r = reopen(v[2], v[2], atoi(v[3]));
  else if (!strcmp(w, "switch") && c > 4) r = reopen(v[2], v[3], atoi(v[4]));
  else if (!strcmp(w, "damage") && c > 3) r = damage(v[2], atoi(v[3]));
  else if (!strcmp(w, "busy")) r = busy(v[2]);
  else if (!strcmp(w, "speed")) r = speed(v[2], c < 4);
  fflush(stdout); _exit(r);   // CedarC crashes in its exit handlers
}
