// Jellyfin downloads: see download.h. The film comes in as "name.part" and gets its name when it's whole, so a film in
// the list can always be played. A small one comes as pieces from the server's converter, put after each other. Every SYNC_BYTES the card is made to write what it has, and only what's known to be
// written counts after a power cut: the file is cut back to there and goes on (Range).
#include "download.h"
#include "kino.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libavformat/avio.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>

#define SYNC_BYTES (32 << 20)
#define KEEP_FREE (500LL << 20)   // always left on the card
#define BLOCK (256 << 10)

typedef struct { DlItem d; int tries; Uint32 retry_at; int64_t safe; int safe_piece; double sent, pos; } Ent;   // safe: of done and piece, what the card has for certain
// sent, pos: how far it's watched (seconds, -1 seen, 0 not), as last told to the server and as it is now in resume.txt
static Ent *ents; static int nents, cap;
static SDL_mutex *mx; static SDL_cond *cv; static SDL_Thread *th;
static volatile int quitting, holding, cancel;   // cancel: the one coming in is to be deleted
static char list_path[1100], folder[1024];
static volatile unsigned changes;
static volatile double speed[2];   // bytes a second; [1] small: of `most`, so it's the film's length that counts

static Ent *find(const char *id) { for (int i = 0; i < nents; i++) if (!strcmp(ents[i].d.id, id)) return &ents[i]; return NULL; }
static void drop(Ent *e) { nents--; memmove(e, e + 1, (size_t)(ents + nents - e) * sizeof *e); }   // under mx
static int here(const Ent *e) { return e->d.state != DL_GONE && e->d.state != DL_OWED; }
static void part_of(const DlItem *d, char *out, size_t n) { snprintf(out, n, "%s.part", d->path); }
static int64_t file_size(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode) ? (int64_t)st.st_size : -1; }

// --- the list: "state<TAB>size<TAB>done<TAB>id<TAB>series id<TAB>path<TAB>title<TAB>why<TAB>small|orig<TAB>piece<TAB>
// pieces<TAB>most<TAB>audio<TAB>sent" (state: wait, done, failed, gone, owed)
static void list_save(void) {   // under mx
  char tmp[1110]; snprintf(tmp, sizeof tmp, "%s.tmp", list_path);
  FILE *f = fopen(tmp, "w"); if (!f) return;
  for (int i = 0; i < nents; i++) {
    DlItem *d = &ents[i].d;
    fprintf(f, "%s\t%lld\t%lld\t%s\t%s\t%s\t%s\t%s\t%s\t%d\t%d\t%lld\t%d\t%.1f\n", d->state == DL_DONE ? "done" : d->state == DL_FAILED ? "failed" : d->state == DL_GONE ? "gone" : d->state == DL_OWED ? "owed" : "wait",
            (long long)d->size, (long long)ents[i].safe, d->id, d->series_id, d->path, d->title, d->why, d->small ? "small" : "orig", ents[i].safe_piece,
            d->pieces, (long long)d->most, d->audio, ents[i].sent);
  }
  fflush(f); fsync(fileno(f));
  int bad = ferror(f);
  if (fclose(f) || bad) { unlink(tmp); return; }   // no room: the old list stays
  rename(tmp, list_path);
}
static Ent *ent_new(void) {   // under mx
  if (nents == cap) { cap = cap ? cap * 2 : 16; ents = realloc(ents, cap * sizeof *ents); }
  memset(&ents[nents], 0, sizeof *ents);
  return &ents[nents++];
}
static void list_load(void) {
  FILE *f = fopen(list_path, "r"); if (!f) return;
  char line[1600];
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = 0;
    char *v[14], *p = line; int n = 0;
    while (n < 14 && p) v[n++] = strsep(&p, "\t");
    if (n < 8 || !*v[3] || *v[5] != '/') continue;
    DlItem d = { 0 };
    d.state = !strcmp(v[0], "done") ? DL_DONE : !strcmp(v[0], "failed") ? DL_FAILED : !strcmp(v[0], "gone") ? DL_GONE : !strcmp(v[0], "owed") ? DL_OWED : DL_WAIT;
    d.size = atoll(v[1]); d.done = atoll(v[2]);
    snprintf(d.id, sizeof d.id, "%s", v[3]); snprintf(d.series_id, sizeof d.series_id, "%s", v[4]);
    snprintf(d.path, sizeof d.path, "%s", v[5]); snprintf(d.title, sizeof d.title, "%s", v[6]); snprintf(d.why, sizeof d.why, "%s", v[7]);
    if (n >= 13) { d.small = !strcmp(v[8], "small"); d.piece = atoi(v[9]); d.pieces = atoi(v[10]); d.most = atoll(v[11]); d.audio = atoi(v[12]); }
    if (d.state == DL_DONE && file_size(d.path) < 0) d.state = DL_OWED;   // deleted on a computer: dl_positions sees if that's all
    if (d.state != DL_DONE && d.state != DL_OWED) {
      char part[910]; part_of(&d, part, sizeof part);
      int64_t have = file_size(part);
      if (have < d.done) d.done = have > 0 && !d.small ? have : 0;   // small: only whole pieces, and where they end isn't known
      if (!d.done) d.piece = 0;
    }
    Ent *e = ent_new(); e->d = d; e->safe = d.done; e->safe_piece = d.piece; e->sent = e->pos = n == 14 ? atof(v[13]) : 0;
  }
  fclose(f);
}

// --- names on the card ---------------------------------------------------------------------------------------------------
static void clean(const char *s, char *out, size_t n) {   // what exFAT and FAT32 can't have in a name is left out
  size_t k = 0;
  for (; *s && k + 1 < n; s++) {
    unsigned char c = (unsigned char)*s;
    if (c < 32 || strchr("\\/:*?\"<>|", c)) c = ' ';
    if (c == ' ' && (k == 0 || out[k - 1] == ' ')) continue;
    if (c == '.' && k == 0) continue;   // hidden files
    out[k++] = (char)c;
  }
  if (*s) while (k && ((unsigned char)*s & 0xc0) == 0x80) { s--; k--; }   // cut short: not in the middle of a character
  while (k && (out[k - 1] == ' ' || out[k - 1] == '.')) k--;
  out[k] = 0;
}
static void make_path(const JfItem *it, const char *ext, char *out, size_t n) {   // under mx
  char name[130], base[600];
  clean(it->name, name, sizeof name); if (!*name) snprintf(name, sizeof name, "%.12s", it->id);
  if (!strcmp(it->type, "Episode")) {
    char series[110]; clean(it->series, series, sizeof series); if (!*series) snprintf(series, sizeof series, "Series");
    char season[24]; if (it->season) snprintf(season, sizeof season, "Season %d", it->season); else snprintf(season, sizeof season, "Specials");
    if (it->index) snprintf(base, sizeof base, "%s/%s/S%02dE%02d %s", series, season, it->season, it->index, name);
    else snprintf(base, sizeof base, "%s/%s/%s", series, season, name);
  } else if (it->year) snprintf(base, sizeof base, "%s (%d)", name, it->year);
  else snprintf(base, sizeof base, "%s", name);
  for (int k = 1;; k++) {   // two films of the same name: the second gets a number
    if (k == 1) snprintf(out, n, "%.255s/%s.%s", folder, base, ext); else snprintf(out, n, "%.255s/%s [%d].%s", folder, base, k, ext);
    int taken = file_size(out) >= 0;
    for (int i = 0; i < nents && !taken; i++) taken = !strcmp(ents[i].d.path, out);
    if (!taken) return;
  }
}
static void mkdirs(const char *file) {
  char p[900]; snprintf(p, sizeof p, "%s", file);
  for (char *s = p + strlen(folder); s && *s; s = strchr(s + 1, '/')) { *s = 0; mkdir(p, 0755); *s = '/'; }
}

// --- deleting ------------------------------------------------------------------------------------------------------------
static void delete_files(const DlItem *d) {
  char dir[900], p[1200]; snprintf(dir, sizeof dir, "%s", d->path);
  char *base = strrchr(dir, '/'); if (!base) return;
  *base++ = 0;
  char *dot_ = strrchr(base, '.'); if (dot_) *dot_ = 0;
  size_t l = strlen(base);
  unlink(d->path); part_of(d, p, sizeof p); unlink(p);
  static const char *const EXT[] = { ".jpg", ".srt", ".ass", ".ssa", ".vtt", ".sub", ".tmp", NULL };
  DIR *o = opendir(dir); struct dirent *e;
  while (o && (e = readdir(o))) {   // its cover and subtitles: "name.jpg", "name.en.srt"
    const char *x = strrchr(e->d_name, '.');
    if (strncmp(e->d_name, base, l) || e->d_name[l] != '.' || !x) continue;
    for (int i = 0; EXT[i]; i++) if (!strcasecmp(x, EXT[i])) { snprintf(p, sizeof p, "%s/%s", dir, e->d_name); unlink(p); break; }
  }
  if (o) closedir(o);
  // the season's and the series' folders, when nothing else is in them (the series: but the cover Kino put there)
  while (strlen(dir) > strlen(folder) && !strncmp(dir, folder, strlen(folder))) {
    int other = 0, cover = 0;
    if (!(o = opendir(dir))) break;
    while ((e = readdir(o))) if (!strcmp(e->d_name, "poster.jpg")) cover = 1; else if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) other = 1;
    closedir(o);
    if (other) break;
    if (cover) { snprintf(p, sizeof p, "%s/poster.jpg", dir); unlink(p); }
    if (rmdir(dir)) break;
    *strrchr(dir, '/') = 0;
  }
  fprintf(stderr, "download: deleted %.8s\n", d->id);
}

// --- fetching ------------------------------------------------------------------------------------------------------------
static int stop_now(void *u) { (void)u; return quitting || holding || cancel; }
static const AVIOInterruptCB CB = { stop_now, NULL };

static int open_url(AVIOContext **io, const char *url, int64_t from, int secs) {
  char hdr[600]; jf_auth_headers(hdr, sizeof hdr);
  AVDictionary *o = NULL;
  av_dict_set(&o, "headers", hdr, 0);
  av_dict_set_int(&o, "timeout", secs * 1000000LL, 0);
  if (from > 0) av_dict_set_int(&o, "offset", from, 0);
  int r = avio_open2(io, url, AVIO_FLAG_READ, &CB, &o);
  av_dict_free(&o);
  return r;
}

static int small_file(const char *url, const char *path, int secs) {   // a cover or a subtitle: nice to have, never a reason to fail
  if (file_size(path) > 0) return 1;
  AVIOContext *io = NULL; char tmp[1200]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
  if (open_url(&io, url, 0, secs) < 0) return 0;
  FILE *f = fopen(tmp, "wb"); unsigned char b[8192]; int got = 0; long all = 0;
  while (f && all < (16 << 20) && (got = avio_read(io, b, sizeof b)) > 0) { all += got; if (fwrite(b, 1, got, f) != (size_t)got) { all = 0; break; } }
  avio_closep(&io);
  if (!f) return 0;
  if (fclose(f) || got != AVERROR_EOF || !all || rename(tmp, path)) { unlink(tmp); return 0; }
  return 1;
}
static void small_files(const DlItem *d, const JfFile *f, int last) {
  char base[900], p[1000], url[1400];
  snprintf(base, sizeof base, "%s", d->path);
  char *x = strrchr(base, '.'); if (x) *x = 0;
  if (*d->series_id) {   // the series' cover, for its folder (Videos/Downloads/<series>)
    snprintf(p, sizeof p, "%s", d->path);
    char *s = strchr(p + strlen(folder) + 1, '/');
    if (s) { snprintf(s, sizeof p - (s - p), "/poster.jpg"); jf_cover_url(d->series_id, url, sizeof url); small_file(url, p, 15); }
  } else { snprintf(p, sizeof p, "%s.jpg", base); jf_cover_url(d->id, url, sizeof url); small_file(url, p, 15); }
  for (int i = 0; i < f->nsubs && !stop_now(NULL); i++) {
    int same = 0;   // two in the same language: "name.en.srt", "name.2.en.srt"
    for (int k = 0; k < i; k++) same += !strcmp(f->subs[k].lang, f->subs[i].lang);
    char num[8] = ""; if (same) snprintf(num, sizeof num, ".%d", same + 1);
    snprintf(p, sizeof p, "%s%s%s%s.%s", base, num, *f->subs[i].lang ? "." : "", f->subs[i].lang, f->subs[i].ext);
    if (!small_file(f->subs[i].url, p, last ? 180 : 20) && !last) break;   // the server takes them out of the film first, that can take minutes: at the end
  }
}

// --- how far they're watched, for the server -------------------------------------------------------------------------------
static volatile int pos_new; static Uint32 pos_at, pos_by, quit_by;   // pos_new: something to send, from pos_at on
static int pos_late(void *u) { (void)u; return (Sint32)(SDL_GetTicks() - (quitting ? quit_by : pos_by)) > 0; }   // quitting: a moment for all of them
static void send_positions(void) {   // on the thread, not under mx; also between two blocks of a download
  static const AVIOInterruptCB late = { pos_late, NULL };
  if (!pos_new || (pos_at && !quitting && (Sint32)(SDL_GetTicks() - pos_at) < 0) || wifi_state() == WIFI_OFF || !jf_logged_in()) return;
  for (;;) {
    if (quitting ? pos_late(NULL) : holding) return;   // holding: a film waits for the Wi-Fi
    pos_by = SDL_GetTicks() + 8000;
    char id[40] = ""; double pos = 0;
    SDL_LockMutex(mx);
    for (int i = 0; i < nents && !*id; i++) if ((ents[i].d.state == DL_DONE || ents[i].d.state == DL_OWED) && ents[i].pos != ents[i].sent) { snprintf(id, sizeof id, "%s", ents[i].d.id); pos = ents[i].pos; }
    if (!*id) pos_new = 0;
    SDL_UnlockMutex(mx);
    if (!*id) return;
    if (pos && !jf_tell_pos(id, pos, &late)) {
      pos_at = SDL_GetTicks() + 60000; if (!pos_at) pos_at = 1;
      return;
    }
    SDL_LockMutex(mx);
    Ent *e = find(id); if (e) { e->sent = pos; if (e->d.state == DL_OWED && e->pos == pos) drop(e); list_save(); }
    SDL_UnlockMutex(mx);
    fprintf(stderr, "download: %.8s watched to %.0f s: the server knows\n", id, pos);
  }
}

static int64_t room(const char *dir) { struct statfs s; return statfs(dir, &s) ? -1 : (int64_t)s.f_bavail * s.f_bsize; }
static void progress(const DlItem *d, int synced) {
  SDL_LockMutex(mx);
  Ent *e = find(d->id);
  if (e) {
    e->d.size = d->size; e->d.done = d->done; e->d.piece = d->piece; e->d.pieces = d->pieces;
    if (synced) { e->safe = d->done; e->safe_piece = d->piece; list_save(); }
  }
  SDL_UnlockMutex(mx);
  if (!quitting && !holding) send_positions();
}

static volatile double rate;   // bytes a second that came in of this one, for the screen (speed[1] goes by the film's length)
static void measured(int small, double now, double bytes) {
  rate = rate > 0 ? rate * .7 + bytes * .3 : bytes;
  speed[small] = speed[small] > 0 ? speed[small] * .7 + now * .3 : now;
}

enum { R_DONE, R_STOPPED, R_NET, R_SERVER, R_FAILED };   // R_SERVER: it answers, but without the film: a few tries
static int no_card(char *why, size_t wn) {
  snprintf(why, wn, errno == ENOSPC ? "The card is full" : errno == EFBIG ? "Too big for this card (FAT32)" : "Can't write to the card");
  return R_FAILED;
}
static int part_open(const DlItem *d, const char *part) {   // cut back to what's known to be there
  mkdirs(d->path);
  int fd = open(part, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
  if (fd >= 0 && (ftruncate(fd, d->done) || lseek(fd, d->done, SEEK_SET) != d->done)) { int e = errno; close(fd); errno = e; fd = -1; }
  return fd;
}
static int put(int fd, const unsigned char *b, int n) {
  int w = 0;
  while (w < n) { ssize_t k = write(fd, b + w, n - w); if (k < 0 && errno == EINTR) continue; if (k <= 0) break; w += (int)k; }
  return w == n;
}
static int sync_part(const DlItem *d, int fd, char *why, size_t wn) {   // 0: the card can't take more
  if (fsync(fd)) { no_card(why, wn); return 0; }
  progress(d, 1);
  int64_t left = room(folder);
  if (left >= 0 && left < KEEP_FREE / 4) { snprintf(why, wn, "The card is full"); return 0; }
  return 1;
}
static int part_end(DlItem *d, int fd, int r, const JfFile *f, char *why, size_t wn) {   // closes it; whole: it gets its name
  if (fsync(fd) && r != R_FAILED) r = no_card(why, wn);
  if (close(fd) && r == R_DONE) r = no_card(why, wn);
  if (r != R_DONE) return r;
  small_files(d, f, 1);   // those that didn't come the first time
  char part[910]; part_of(d, part, sizeof part);
  if (file_size(part) != d->size || rename(part, d->path)) { d->done = 0; d->piece = 0; r = no_card(why, wn); }
  return r;
}

// One piece of a small film, whole or not at all: its bytes, or FFmpeg's error (0: empty).
static int get_piece(const char *url, unsigned char **b, int *cap) {
  AVIOContext *io = NULL;
  int e = open_url(&io, url, 0, 60);   // the first one waits for the converter to get there
  if (e < 0) return e;
  int n = 0, got;
  for (;;) {
    if (n + 65536 > *cap) {
      if (*cap >= 64 << 20) { n = 0; got = AVERROR_INVALIDDATA; break; }
      int c = *cap ? *cap * 2 : 1 << 20; unsigned char *x = realloc(*b, c);
      if (!x) { got = AVERROR(ENOMEM); break; }
      *b = x; *cap = c;
    }
    if ((got = avio_read(io, *b + n, 65536)) <= 0) break;
    n += got;
  }
  avio_closep(&io);
  if (got != AVERROR_EOF && got) return got;
  return n && (**b != 0x47 || n % 188) ? AVERROR_INVALIDDATA : n;   // a .ts is packets of 188 bytes that begin with 0x47
}
// When its picture begins, in seconds (the first PES of a video stream with a time), or -1
static double piece_start(const unsigned char *b, int n) {
  for (; n >= 188; b += 188, n -= 188) {
    if (b[0] != 0x47 || !(b[1] & 0x40) || !(b[3] & 0x10)) continue;
    int o = 4 + (b[3] & 0x20 ? 1 + b[4] : 0);
    if (o + 14 > 188) continue;
    const unsigned char *p = b + o;
    if (p[0] || p[1] || p[2] != 1 || (p[3] & 0xF0) != 0xE0 || !(p[7] & 0x80)) continue;
    return ((int64_t)(p[9] >> 1 & 7) << 30 | p[10] << 22 | (p[11] >> 1) << 15 | p[12] << 7 | p[13] >> 1) / 90000.;
  }
  return -1;
}
static int http_error(int e) { return e == AVERROR_HTTP_NOT_FOUND || e == AVERROR_HTTP_BAD_REQUEST || e == AVERROR_HTTP_FORBIDDEN || e == AVERROR_HTTP_OTHER_4XX || e == AVERROR_HTTP_SERVER_ERROR; }
static int fetch_small(DlItem *d, char *why, size_t wn) {
  JfSmall s; JfFile f = { 0 };
  int how = jf_small_open(d->id, d->audio, &s, &f, &CB);
  if (how != JF_FILE_OK) {
    if (stop_now(NULL)) return R_STOPPED;
    if (how == JF_FILE_GONE) snprintf(why, wn, "It isn't on the server any more");
    else if (how == JF_FILE_CONVERT) snprintf(why, wn, "The server won't convert it");
    else return R_NET;
    return R_FAILED;
  }
  if (d->pieces != s.n) { d->pieces = s.n; d->done = d->piece = 0; progress(d, 1); }   // new, or cut up differently than when it began
  char part[910]; part_of(d, part, sizeof part);
  int fd = part_open(d, part);
  if (fd < 0) { jf_small_close(&s); return no_card(why, wn); }
  fprintf(stderr, "download: %.8s small, from piece %d of %d (%.1f MB)\n", d->id, d->piece, d->pieces, d->done / 1e6);
  small_files(d, &f, 0);
  unsigned char *b = NULL; int cap = 0, r = R_DONE;
  int64_t synced = d->done, each = d->most / s.n, came = 0; int mark = -1; Uint32 t0 = 0; double last = -1;
  while (d->piece < s.n) {
    int got = stop_now(NULL) ? AVERROR_EXIT : get_piece(s.piece[d->piece], &b, &cap);
    if (got <= 0) {
      if (stop_now(NULL)) { r = R_STOPPED; break; }
      // The playlist is made from the film's length on paper, and can have a piece more at the end than there is film
      if (d->piece >= s.n - 2 && d->piece > 10 && (!got || http_error(got))) { fprintf(stderr, "download: ends at piece %d of %d\n", d->piece, s.n); break; }
      fprintf(stderr, "download: piece %d: %s\n", d->piece, got ? av_err2str(got) : "empty");
      r = !got || http_error(got) || got == AVERROR_INVALIDDATA ? R_SERVER : R_NET; break;
    }
    // Asked for one after the end, the server gives the film's last seconds once more. (Only the first after a break isn't checked)
    double at = piece_start(b, got);
    if (d->piece >= s.listed && at >= 0 && at <= last + 1) { fprintf(stderr, "download: the film ends at piece %d of %d\n", d->piece, s.n); break; }
    last = at;
    if (!put(fd, b, got)) { r = no_card(why, wn); break; }
    d->done += got; d->piece++;
    // The size so far, and the rest like that; the first minutes (titles, a dark opening) don't decide it alone
    d->size = d->done + (s.n - d->piece) * ((d->done + 60 * each) / (d->piece + 60));
    if (d->done - synced >= SYNC_BYTES) { if (!sync_part(d, fd, why, wn)) { r = R_FAILED; break; } synced = d->done; }
    else progress(d, 0);
    Uint32 t = SDL_GetTicks();
    if (mark < 0) mark = d->piece, came = d->done, t0 = t;   // from the second one: the first had to wait
    else if (t - t0 >= 5000) { measured(1, (double)(d->piece - mark) * each * 1000 / (t - t0), (d->done - came) * 1000.0 / (t - t0)); mark = d->piece; came = d->done; t0 = t; }
  }
  free(b);
  jf_small_close(&s);
  if (r == R_DONE) d->size = d->done;
  r = part_end(d, fd, r, &f, why, wn);
  if (r == R_SERVER) snprintf(why, wn, "The server couldn't convert it");
  return r;
}

static int fetch(DlItem *d, char *why, size_t wn) {   // d: a copy; the list is updated through progress()
  if (d->small) return fetch_small(d, why, wn);
  JfFile f; int how = jf_file(d->id, &f, &CB);
  if (stop_now(NULL)) return R_STOPPED;
  if (how == JF_FILE_NOANSWER || how == JF_FILE_LOGIN) return R_NET;
  if (how == JF_FILE_GONE) { snprintf(why, wn, "It isn't on the server any more"); return R_FAILED; }
  if (how == JF_FILE_CONVERT) { snprintf(why, wn, "The server has to convert it"); return R_FAILED; }
  char part[910]; part_of(d, part, sizeof part);
  if (d->size != f.size) { d->size = f.size; d->done = 0; progress(d, 1); }   // another file on the server than when it began
  int fd = part_open(d, part);
  if (fd < 0) return no_card(why, wn);
  small_files(d, &f, 0);
  int r = R_NET; AVIOContext *io = NULL;
  int e = d->done < d->size ? open_url(&io, f.url, d->done, 15) : 0;
  if (e == AVERROR_HTTP_NOT_FOUND || e == AVERROR_HTTP_FORBIDDEN) { snprintf(why, wn, "The server won't give it out"); close(fd); return R_FAILED; }
  if (e < 0 && d->done > 0 && !stop_now(NULL) && open_url(&io, f.url, 0, 15) >= 0) {
    if (io->seekable & AVIO_SEEKABLE_NORMAL) avio_closep(&io);   // it does Range: that was the network, what's here is kept
    else {   // something between us and the server doesn't: from the start
      fprintf(stderr, "download: can't go on from %.1f MB, starting over\n", d->done / 1e6);
      d->done = 0; progress(d, 1); e = ftruncate(fd, 0) || lseek(fd, 0, SEEK_SET) ? -1 : 0;
    }
  }
  int64_t all = io ? avio_size(io) : -1;
  if (io && all > 0 && all != d->size) { d->size = all; if (d->done) { d->done = 0; avio_closep(&io); progress(d, 1); close(fd); return R_NET; } }
  fprintf(stderr, "download: %.8s from %.1f of %.1f MB%s%s\n", d->id, d->done / 1e6, d->size / 1e6, e < 0 ? ": " : "", e < 0 ? av_err2str(e) : "");
  unsigned char *b = malloc(BLOCK);
  int64_t synced = d->done, mark = d->done; Uint32 t0 = SDL_GetTicks();
  while (e >= 0 && b) {
    if (d->done >= d->size) { r = R_DONE; break; }
    int64_t want = d->size - d->done;
    int got = avio_read(io, b, want < BLOCK ? (int)want : BLOCK);
    if (got <= 0) { if (stop_now(NULL)) r = R_STOPPED; else fprintf(stderr, "download: broke off at %.1f MB: %s\n", d->done / 1e6, av_err2str(got)); break; }
    if (!put(fd, b, got)) { r = no_card(why, wn); break; }
    d->done += got;
    if (d->done - synced >= SYNC_BYTES) { if (!sync_part(d, fd, why, wn)) { r = R_FAILED; break; } synced = d->done; }
    else progress(d, 0);
    Uint32 t = SDL_GetTicks();
    if (t - t0 >= 2000) { double v = (d->done - mark) * 1000.0 / (t - t0); measured(0, v, v); mark = d->done; t0 = t; }
  }
  free(b); avio_closep(&io);
  return part_end(d, fd, r, &f, why, wn);
}

static int worker(void *u) {
  (void)u;
  static const Uint32 AGAIN[] = { 5000, 15000, 60000, 300000 };
  int was_off = 0;
  SDL_LockMutex(mx);
  while (!quitting) {
    int gone = -1, next = -1; Uint32 now = SDL_GetTicks();
    for (int i = 0; i < nents && gone < 0; i++) if (ents[i].d.state == DL_GONE) gone = i;
    if (gone >= 0) {   // the files first: a power cut in between, and the list still knows them
      DlItem d = ents[gone].d;
      SDL_UnlockMutex(mx); delete_files(&d); SDL_LockMutex(mx);
      Ent *e = find(d.id);
      if (e && e->pos != e->sent) { e->d.state = DL_OWED; e->d.done = e->safe = 0; }
      else if (e) drop(e);
      list_save(); changes++;
      continue;
    }
    int off = wifi_state() == WIFI_OFF;
    if (was_off && !off) for (int i = 0; i < nents; i++) ents[i].tries = 0, ents[i].retry_at = 0, pos_at = 0;   // back: at once
    was_off = off;
    if (pos_new && !off && !holding && (!pos_at || (Sint32)(now - pos_at) >= 0)) {
      SDL_UnlockMutex(mx); send_positions(); SDL_LockMutex(mx);
      if (quitting || holding) continue;
    }
    for (int i = 0; i < nents && next < 0; i++)
      if (ents[i].d.state == DL_WAIT && (!ents[i].retry_at || (Sint32)(now - ents[i].retry_at) >= 0)) next = i;
    if (next < 0 || off || holding || !jf_logged_in()) { SDL_CondWaitTimeout(cv, mx, 500); continue; }
    Ent *e = &ents[next]; e->d.state = DL_RUN; cancel = 0;
    DlItem d = e->d; char why[64] = "";
    SDL_UnlockMutex(mx);
    int64_t from = d.done;
    rate = 0;
    int r = fetch(&d, why, sizeof why);
    SDL_LockMutex(mx);
    if (!(e = find(d.id))) continue;
    e->d.size = d.size; e->d.done = e->safe = d.done; e->d.piece = e->safe_piece = d.piece; e->d.pieces = d.pieces;
    if (e->d.state == DL_GONE) continue;
    if (r == R_SERVER) r = d.done <= from && e->tries >= 3 ? R_FAILED : R_NET;
    if (r == R_NET) why[0] = 0;
    e->d.state = r == R_DONE ? DL_DONE : r == R_FAILED ? DL_FAILED : DL_WAIT;
    snprintf(e->d.why, sizeof e->d.why, "%s", why);
    if (r == R_NET) {
      if (d.done > from) e->tries = 0;   // it got somewhere
      int k = e->tries < 3 ? e->tries : 3; e->tries++;
      e->retry_at = SDL_GetTicks() + AGAIN[k]; if (!e->retry_at) e->retry_at = 1;
    } else e->tries = 0, e->retry_at = 0;
    if (r == R_DONE) { changes++; fprintf(stderr, "download: %.8s is on the card\n", d.id); }
    if (r == R_FAILED) fprintf(stderr, "download: %.8s failed: %s\n", d.id, why);
    list_save();
  }
  SDL_UnlockMutex(mx);
  send_positions();   // Kino is closed right after a film: a moment to tell it, else the next time
  return 0;
}

// --- for the rest of Kino --------------------------------------------------------------------------------------------------
void dl_start(const char *user_dir, const char *videos_dir) {
  snprintf(list_path, sizeof list_path, "%s/downloads.txt", user_dir);
  snprintf(folder, sizeof folder, "%s/Downloads", videos_dir);
  mx = SDL_CreateMutex(); cv = SDL_CreateCond();
  list_load();
  th = SDL_CreateThread(worker, "download", NULL);
}
void dl_stop(void) {
  if (!th) return;
  SDL_LockMutex(mx); quit_by = SDL_GetTicks() + 3000; quitting = 1; SDL_CondSignal(cv); SDL_UnlockMutex(mx);
  SDL_WaitThread(th, NULL); th = NULL;
}
void dl_hold(int on) {
  if (!th || holding == on) return;
  SDL_LockMutex(mx); holding = on; SDL_CondSignal(cv); SDL_UnlockMutex(mx);
}
int dl_get(const char *id, DlItem *out) {
  if (!th || !*id) return DL_NONE;
  SDL_LockMutex(mx);
  Ent *e = find(id); int s = e && here(e) ? e->d.state : DL_NONE;
  if (s && out) *out = e->d;
  SDL_UnlockMutex(mx);
  return s;
}
int dl_get_path(const char *path, DlItem *out) {
  if (!th) return DL_NONE;
  int s = DL_NONE;
  SDL_LockMutex(mx);
  for (int i = 0; i < nents && !s; i++)
    if (here(&ents[i]) && !strcmp(ents[i].d.path, path)) { s = ents[i].d.state; if (out) *out = ents[i].d; }
  SDL_UnlockMutex(mx);
  return s;
}
int dl_add(const JfItem *it, const JfFile *f, int small) {
  if (!th) return 0;
  SDL_LockMutex(mx);
  Ent *old = find(it->id);
  if (old && old->d.state == DL_OWED) { drop(old); old = NULL; }   // back again: resume.txt still has its place
  int ok = !old;   // still being deleted: not yet
  if (ok) {
    DlItem d = { .state = DL_WAIT, .size = small ? f->small : f->size, .small = small, .most = small ? f->small : 0, .audio = small ? f->audio : -1 };
    snprintf(d.id, sizeof d.id, "%s", it->id);
    if (!strcmp(it->type, "Episode")) snprintf(d.series_id, sizeof d.series_id, "%s", it->series_id);
    make_path(it, small ? "ts" : f->ext, d.path, sizeof d.path);
    if (!strcmp(it->type, "Episode") && it->index) snprintf(d.title, sizeof d.title, "S%d · E%d · %.200s", it->season, it->index, it->name);
    else snprintf(d.title, sizeof d.title, "%s", it->name);
    for (char *p = d.title; *p; p++) if (*p == '\t' || *p == '\n' || *p == '\r') *p = ' ';
    ent_new()->d = d;
    mkdir(folder, 0755);
    list_save(); SDL_CondSignal(cv);
  }
  SDL_UnlockMutex(mx);
  return ok;
}
void dl_remove(const char *id) {
  if (!th) return;
  SDL_LockMutex(mx);
  Ent *e = find(id);
  if (e) { if (e->d.state == DL_RUN) cancel = 1; e->d.state = DL_GONE; list_save(); SDL_CondSignal(cv); }
  SDL_UnlockMutex(mx);
}
void dl_retry(const char *id) {
  if (!th) return;
  SDL_LockMutex(mx);
  Ent *e = find(id);
  if (e && (e->d.state == DL_FAILED || e->d.state == DL_WAIT)) { e->d.state = DL_WAIT; e->d.why[0] = 0; e->tries = 0; e->retry_at = 0; list_save(); SDL_CondSignal(cv); }
  SDL_UnlockMutex(mx);
}
int dl_left(int *pct) {
  int n = 0; if (pct) *pct = -1;
  if (!th) return 0;
  SDL_LockMutex(mx);
  for (int i = 0; i < nents; i++) {
    DlItem *d = &ents[i].d;
    if (d->state != DL_WAIT && d->state != DL_RUN) continue;
    n++;
    if (d->state == DL_RUN && pct) *pct = dl_pct(d);
  }
  SDL_UnlockMutex(mx);
  return n;
}
int dl_pending(int i, DlItem *out) {
  static const int ORDER[] = { DL_RUN, DL_WAIT, DL_FAILED };
  int s = DL_NONE;
  if (!th) return s;
  SDL_LockMutex(mx);
  for (int o = 0; o < 3 && !s; o++)
    for (int k = 0; k < nents && !s; k++) if (ents[k].d.state == ORDER[o] && !i--) { s = ORDER[o]; if (out) *out = ents[k].d; }
  SDL_UnlockMutex(mx);
  return s;
}
int dl_going(const char *path) {
  int g = 0;
  if (!th) return 0;
  SDL_LockMutex(mx);
  for (int i = 0; i < nents && !g; i++) g = ents[i].d.state == DL_GONE && !strcmp(ents[i].d.path, path);
  SDL_UnlockMutex(mx);
  return g;
}
int dl_coming(const char *dir) {
  int n = 0; size_t l = strlen(dir);
  if (!th) return 0;
  SDL_LockMutex(mx);
  for (int i = 0; i < nents; i++) {
    const DlItem *d = &ents[i].d;
    n += (d->state == DL_WAIT || d->state == DL_RUN || d->state == DL_FAILED) && !strncmp(d->path, dir, l) && d->path[l] == '/';
  }
  SDL_UnlockMutex(mx);
  return n;
}
int dl_pct(const DlItem *d) { return d->small && d->pieces ? (int)(d->piece * 100LL / d->pieces) : d->size > 0 ? (int)(d->done * 100 / d->size) : 0; }
double dl_secs(const DlItem *d) {
  double left = d->small ? d->most * (d->pieces ? 1 - (double)d->piece / d->pieces : 1) : d->size - d->done, v = speed[!!d->small];
  return v > 0 ? left / v : 0;
}
double dl_rate(void) { return rate; }
int64_t dl_free(void) {
  char up[1024]; snprintf(up, sizeof up, "%s", folder); char *s = strrchr(up, '/'); if (s) *s = 0;   // Videos: always there
  int64_t left = room(up);
  if (left < 0 || !th) return left;
  SDL_LockMutex(mx);
  for (int i = 0; i < nents; i++) if (ents[i].d.state == DL_WAIT || ents[i].d.state == DL_RUN) left -= ents[i].d.size - ents[i].d.done;
  SDL_UnlockMutex(mx);
  return left > 0 ? left : 0;
}
int dl_fits(int64_t size, char *why, size_t n) {
  struct statfs s; char up[1024]; snprintf(up, sizeof up, "%s", folder); char *e = strrchr(up, '/'); if (e) *e = 0;
  if (size >= (4LL << 30) - 1 && !statfs(up, &s) && (unsigned)s.f_type == 0x4d44u) { snprintf(why, n, "The card is FAT32: no file over 4 GB fits on it."); return 0; }
  int64_t left = dl_free();
  if (left >= 0 && left < size + KEEP_FREE) { snprintf(why, n, "Not enough room on the card."); return 0; }
  return 1;
}
void dl_positions(void) {   // on Kino's own thread: resume.txt is its
  if (!th) return;
  SDL_LockMutex(mx);
  for (int i = nents - 1; i >= 0; i--) {
    double pos = 0;
    if (ents[i].d.state != DL_DONE && ents[i].d.state != DL_OWED) continue;
    int s = store_resume(ents[i].d.path, &pos, NULL);
    ents[i].pos = s == RES_SEEN ? -1 : s == RES_PARTIAL ? (int)pos : 0;
    if (ents[i].pos != ents[i].sent) { pos_new = 1; pos_at = 0; }
    else if (ents[i].d.state == DL_OWED) drop(&ents[i]);
  }
  if (pos_new) SDL_CondSignal(cv);
  SDL_UnlockMutex(mx);
}
unsigned dl_changes(void) { return changes; }
const char *dl_folder(void) { return folder; }
