// Small things from the server (lists, covers), over connections that are kept: over https a new one is a name to look
// up, a connection and a handshake, five waits for the Wi-Fi before the first byte. FFmpeg keeps one open between requests
// (multiple_requests), but only its own HLS code can ask for the next: these are its internal functions, from
// libavformat/url.h and http.h. FFmpeg is linked in at one version (build/fetch.sh); look here when that changes.
#include "kino.h"
#include <libavformat/avio.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct URLContext URLContext;
int ffurl_open_whitelist(URLContext **h, const char *url, int flags, const AVIOInterruptCB *cb, AVDictionary **o, const char *whitelist, const char *blacklist, URLContext *parent);
int ffurl_read2(void *h, uint8_t *buf, int size);
int64_t ffurl_size(URLContext *h);
int ffurl_closep(URLContext **h);
int ff_http_do_new_request2(URLContext *h, const char *url, AVDictionary **o);

#define NCONN 4
#define KEEP_S 30   // the server closes an unused one after a minute or more
typedef struct { URLContext *h; char host[300]; int busy; time_t used; const AVIOInterruptCB *cb; AVIOInterruptCB own; } Conn;
static Conn conns[NCONN];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int stopped(void *c) { const AVIOInterruptCB *cb = ((Conn *)c)->cb; return cb && cb->callback(cb->opaque); }   // whoever uses it now
static time_t now_s(void) { struct timespec t; clock_gettime(CLOCK_BOOTTIME, &t); return t.tv_sec; }   // counts on through a sleep
static int is_http_error(int e) {   // the server did answer
  return e == AVERROR_HTTP_BAD_REQUEST || e == AVERROR_HTTP_UNAUTHORIZED || e == AVERROR_HTTP_FORBIDDEN || e == AVERROR_HTTP_NOT_FOUND ||
         e == AVERROR_HTTP_TOO_MANY_REQUESTS || e == AVERROR_HTTP_OTHER_4XX || e == AVERROR_HTTP_SERVER_ERROR;
}

// One that's open to this host, else a free place for a new one, else NULL (all in use: one that isn't kept, then).
static Conn *take(const char *host) {
  Conn *c = NULL; URLContext *old[NCONN]; int nold = 0; time_t now = now_s();
  pthread_mutex_lock(&lock);
  for (int i = 0; i < NCONN; i++)
    if (!conns[i].busy && conns[i].h && now - conns[i].used > KEEP_S) { old[nold++] = conns[i].h; conns[i].h = NULL; }
  for (int i = 0; i < NCONN; i++) if (!conns[i].busy && conns[i].h && !strcmp(conns[i].host, host) && (!c || conns[i].used > c->used)) c = &conns[i];
  for (int i = 0; i < NCONN && !c; i++) if (!conns[i].busy && !conns[i].h) c = &conns[i];
  for (int i = 0; i < NCONN && !c; i++) if (!conns[i].busy) { c = &conns[i]; old[nold++] = c->h; c->h = NULL; }
  if (c) c->busy = 1;
  pthread_mutex_unlock(&lock);
  for (int i = 0; i < nold; i++) ffurl_closep(&old[i]);
  return c;
}

// over: the connection ended with it. none_ok: no body at all is an answer too, Jellyfin's to a report (204)
static char *body_of(URLContext *h, size_t max, int none_ok, size_t *len, int *err, int *over) {
  size_t n = 0, cap = 16384; char *b = malloc(cap); int got;
  for (;;) {
    if (n > max) { got = AVERROR_INVALIDDATA; break; }   // no real answer is that long
    if (n + 8192 + 1 > cap) b = realloc(b, cap *= 2);
    if ((got = ffurl_read2(h, (uint8_t *)b + n, 8192)) <= 0) break;
    n += got;
  }
  *over = got == AVERROR(EIO) && (n || none_ok) && ffurl_size(h) < 0;   // no length given: it's the end, as far as anyone can tell
  if (got < 0 && got != AVERROR_EOF && !*over) { *err = got; free(b); return NULL; }
  b[n] = 0; *len = n; *err = 0;
  return b;
}

char *net_fetch(const char *url, const AVDictionary *opts, int keep, const AVIOInterruptCB *cb, size_t max, size_t *len, int *err) {
  char host[300]; const char *p = strstr(url, "://"); size_t hl = p ? p + 3 - url + strcspn(p + 3, "/?") : 0, l = 0; int e = AVERROR(EINVAL);
  if (!len) len = &l;
  if (!err) err = &e;
  Conn *c = NULL;
  if (keep && hl && hl < sizeof host) { snprintf(host, sizeof host, "%.*s", (int)hl, url); c = take(host); }
  char *b = NULL;
  for (int again = c && c->h; ; again = 0) {   // a kept one can have been closed at the other end: then once more on a new one
    AVDictionary *o = NULL; av_dict_copy(&o, opts, 0);
    URLContext *one = NULL, **h = c ? &c->h : &one;
    if (c) c->cb = cb;
    if (again) *err = ff_http_do_new_request2(*h, url, &o);
    else {
      if (c) { c->own = (AVIOInterruptCB){ stopped, c }; snprintf(c->host, sizeof c->host, "%s", host); av_dict_set(&o, "multiple_requests", "1", 0); }
      *err = ffurl_open_whitelist(h, url, AVIO_FLAG_READ, c ? &c->own : cb, &o, NULL, NULL, NULL);
    }
    av_dict_free(&o);
    int over = 0;
    if (*err >= 0) b = body_of(*h, max, !keep, len, err, &over);
    if (!b || !c || over || av_dict_get(opts, "post_data", NULL, 0)) ffurl_closep(h);   // after a POST, FFmpeg would send its body with the next request too
    if (b || !again || is_http_error(*err) || *err == AVERROR(ETIMEDOUT) || *err == AVERROR_INVALIDDATA || *err == AVERROR_EXIT) break;
  }
  if (c) { pthread_mutex_lock(&lock); c->cb = NULL; c->used = now_s(); c->busy = 0; pthread_mutex_unlock(&lock); }
  return b;
}
