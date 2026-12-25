// The H700's video engine, pretended: a fixed pattern in real shared memory. What is given back is painted over at once,
// and what the decoder frees is unmapped at once unless held, so a picture used too long shows or crashes.
// FAILAT=n: decoding fails after n packets. STALLAT=n: nothing comes out any more after n. NOINIT=1: it can't be opened.
// OLDABI=1: for a Kino whose kino_ion_hold() has no id.
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
const int kino_cedarc_12 = 1;
enum { N = 19 };
typedef struct { int id, si, fmt, w, h, stride, top, left, bottom, right, fr, ar, a, b, c; int64_t pts, pcr; char *d[4]; } Pic;
typedef struct { char *mem; int fd, held, dead, size; } Buf;
static Buf all[2000]; static int nall; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
typedef struct { Pic pic[N]; int out[N], buf[N], nin, nout, w, h, s, bh, size, max; int64_t pts[100000]; } Dec;
static char in[8 << 20]; static int opens, over, maxout; static long given;
static int one(void) { return 0; } static void none(void) {} static void flush(void *p, int n) { (void)p; (void)n; }
static uint64_t ver(void *s) { (void)s; return 0x3301000012011; }
static int env(const char *n, int d) { const char *e = getenv(n); return e && *e ? atoi(e) : d; }
static void *ops[30], *memo[6];
void *GetVeOpsS(int t) { (void)t; if (!ops[7]) ops[7] = (void *)ver; return ops; }
void *MemAdapterGetOpsS(void) { memo[0] = (void *)one; memo[1] = (void *)none; memo[5] = (void *)flush; return memo; }
void AddVDPlugin(void) {}
static void gone(Buf *b) { munmap(b->mem, b->size); close(b->fd); b->mem = NULL; }
int kino_ion_hold(void *v, unsigned *id) { int fd = -1; pthread_mutex_lock(&mu); for (int i = 0; i < nall; i++) if (all[i].mem == v && !all[i].dead) { all[i].held++; fd = all[i].fd; if (!env("OLDABI", 0)) *id = i + 1; } pthread_mutex_unlock(&mu); return fd; }
void kino_ion_release(void *v) { int ok = 0; pthread_mutex_lock(&mu); for (int i = 0; i < nall; i++) if (all[i].mem == v) { ok = 1; if (--all[i].held < 0) puts("SIM BUG: released too often"); if (!all[i].held && all[i].dead) gone(&all[i]); break; } if (!ok) puts("SIM BUG: released unknown memory"); pthread_mutex_unlock(&mu); }
static void paint(Dec *d, char *m) {
  unsigned char *Y = (unsigned char *)m, *V = Y + d->s * d->bh, *U = V + d->s / 2 * (d->bh / 2);
  for (int y = 0; y < d->bh; y++) for (int x = 0; x < d->s; x++) Y[y * d->s + x] = x >= d->w || y >= d->h ? 235 : x < 8 || y < 8 || x >= d->w - 8 || y >= d->h - 8 ? 220 : 40 + (x * 90 / d->w) + (y * 60 / d->h) + (((x / 40) ^ (y / 40)) & 1) * 20;
  for (int y = 0; y < d->bh / 2; y++) for (int x = 0; x < d->s / 2; x++) { U[y * d->s / 2 + x] = 90 + x * 140 / d->w; V[y * d->s / 2 + x] = 90 + y * 140 / d->h; }
}
void *CreateVideoDecoder(void) { return calloc(1, sizeof(Dec)); }
int InitializeVideoDecoder(void *v, int *info, int *c) { Dec *d = v; if (env("NOINIT", 0)) return -1; d->w = info[1]; d->h = info[2]; if (c[0]) { d->w /= 2; d->h /= 2; } int al = c[19];
  d->s = (d->w + al - 1) / al * al; d->bh = (d->h + 15) & ~15; d->size = d->s * d->bh * 3 / 2; opens++;
  pthread_mutex_lock(&mu); for (int i = 0; i < N; i++) { Buf *b = &all[nall]; b->size = d->size; b->fd = memfd_create("pic", 0); if (ftruncate(b->fd, d->size)) abort(); b->mem = mmap(NULL, d->size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0); d->buf[i] = nall++; paint(d, b->mem); } pthread_mutex_unlock(&mu);
  if (opens == 1) printf("SIM open: %dx%d stride %d\n", d->w, d->h, d->s); return 0; }
void DestroyVideoDecoder(void *v) { Dec *d = v; pthread_mutex_lock(&mu); int left = 0; if (d->size) for (int i = 0; i < N; i++) { Buf *b = &all[d->buf[i]]; b->dead = 1; if (b->held) left++; else gone(b); } pthread_mutex_unlock(&mu); printf("SIM close: %d still held\n", left); fflush(stdout); free(d); }
int RequestVideoStreamBuffer(void *d, int n, char **a, int *la, char **b, int *lb, int i) { (void)d; (void)i; *a = in; *la = n; *b = NULL; *lb = 0; return n > (int)sizeof in; }
static int cmp(const void *a, const void *b) { int64_t x = *(int64_t *)a, y = *(int64_t *)b; return x < y ? -1 : x > y; }
int SubmitVideoStreamData(void *v, void *i, int s) { Dec *d = v; (void)s; memcpy(&d->pts[d->nin++], (char *)i + 16, 8); qsort(d->pts + d->nout, d->nin - d->nout, 8, cmp); return 0; }
int DecodeVideoStream(void *v, int e, int k, int n, int64_t t) { if (((Dec *)v)->nin >= env("FAILAT", 1 << 30)) return -1; (void)e; (void)k; (void)n; (void)t; return 5; }
Pic *RequestPicture(void *v, int s) { Dec *d = v; (void)s; if (d->nin - d->nout < 4 || d->nout >= env("STALLAT", 1 << 30)) return NULL; int i = 0, o = 0; for (int k = 0; k < N; k++) o += d->out[k];
  if (o > maxout) { maxout = o; printf("SIM most out at once: %d\n", o); fflush(stdout); } while (i < N && d->out[i]) i++; if (i == N) { if (!over++) puts("SIM BUG: engine out of pictures"); return NULL; }
  // the emptiest first would hide errors: take the one given back last, as a stack does
  static int last; if (!d->out[last % N]) i = last % N; last = i;
  Pic *p = &d->pic[i]; d->out[i] = 1; p->w = p->stride = d->s; p->h = d->bh; p->right = d->w; p->bottom = d->h; p->pts = d->pts[d->nout++]; p->d[0] = all[d->buf[i]].mem; paint(d, p->d[0]); given++; return p; }
int ReturnPicture(void *v, void *q) { Dec *d = v; Pic *p = q; int i = p - d->pic; if (i < 0 || i >= N || !d->out[i]) { puts("SIM BUG: returned twice"); return -1; } d->out[i] = 0; memset(p->d[0], 200, d->size); return 0; }
