// Jellyfin client: see jellyfin.h. HTTP goes through FFmpeg's avio (custom headers, POST bodies), JSON through
// cJSON. The login (server, user id, access token) and a per-device id live in <user>/jellyfin.txt.
#include "jellyfin.h"
#include "kino.h"   // lang_code
#include "vendor/cJSON.h"
#include <libavformat/avio.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <SDL2/SDL.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static char play_session[80], play_method[16] = "DirectPlay";
typedef struct { char url[700], title[96], lang[16]; } Sub;
static Sub subs[12];
static int nsubs;
static char server[256], user_id[64], user_name[128], token[128], device_id[40], qc_secret[160], path_cfg[1100];

// The server in jellyfin.txt: from the last login, or written there by hand when discovery can't find it
// ("server=192.168.1.20" is enough: http:// and Jellyfin's port 8096 are added when no scheme is given;
// "server=https://jellyfin.example.com" for one behind https).
const char *jf_saved_server(void) { return server; }

static void server_set(const char *s) {
  while (*s == ' ' || *s == '\t') s++;
  const char *sep = strstr(s, "://");
  const char *host = sep ? sep + 3 : s;
  snprintf(server, sizeof server, "%s%s%s", sep ? "" : "http://", s, sep || strchr(host, ':') || strchr(host, '/') ? "" : ":8096");
  size_t l = strlen(server);
  while (l && (server[l - 1] == '/' || server[l - 1] == ' ' || server[l - 1] == '\r')) server[--l] = 0;
}

static void save(void) {
  FILE *f = fopen(path_cfg, "w"); if (!f) return;
  fprintf(f, "server=%s\nuser_id=%s\nuser_name=%s\ntoken=%s\ndevice_id=%s\n", server, user_id, user_name, token, device_id);
  fclose(f);
}

int jf_load(const char *user_dir) {
  snprintf(path_cfg, sizeof path_cfg, "%s/jellyfin.txt", user_dir);
  FILE *f = fopen(path_cfg, "r");
  char line[400];
  while (f && fgets(line, sizeof line, f)) {
    line[strcspn(line, "\n")] = 0;
    char *v = strchr(line, '='); if (!v) continue;
    *v++ = 0;
    if (!strcmp(line, "server")) { if (*v) server_set(v); }
    else if (!strcmp(line, "user_id")) snprintf(user_id, sizeof user_id, "%s", v);
    else if (!strcmp(line, "user_name")) snprintf(user_name, sizeof user_name, "%s", v);
    else if (!strcmp(line, "token")) snprintf(token, sizeof token, "%s", v);
    else if (!strcmp(line, "device_id")) snprintf(device_id, sizeof device_id, "%s", v);
  }
  if (f) fclose(f);
  if (!device_id[0]) {   // one id per Brick, so the server lists it as one device
    unsigned char b[8] = { 0 };
    FILE *r = fopen("/dev/urandom", "rb");
    if (!r || fread(b, 1, 8, r) != 8) { Uint32 t = SDL_GetTicks() ^ (Uint32)time(NULL); memcpy(b, &t, 4); }
    if (r) fclose(r);
    for (int i = 0; i < 8; i++) snprintf(device_id + 2 * i, 3, "%02x", b[i]);
    save();
  }
  return jf_logged_in();
}

void jf_reload(void) {   // connecting elsewhere came to nothing: the saved server and login again
  char p[sizeof path_cfg], *e; snprintf(p, sizeof p, "%s", path_cfg);
  if ((e = strrchr(p, '/'))) { *e = 0; server[0] = token[0] = user_id[0] = 0; jf_load(p); }
}
int jf_logged_in(void) { return server[0] && token[0] && user_id[0]; }
const char *jf_user_name(void) { return user_name; }
void jf_logout(void) { token[0] = user_id[0] = 0; save(); }

// --- HTTP ---------------------------------------------------------------------------------------------------------
// Returns the body (malloc'd, NUL-terminated) or NULL; *err gets FFmpeg's error (e.g. AVERROR_HTTP_UNAUTHORIZED).
void jf_auth_headers(char *out, size_t n) {
  const char *plat = getenv("PLATFORM");
  const char *dev = plat && !strcmp(plat, "h700") ? "Anbernic H700" : W == 1280 ? "TrimUI Smart Pro" : "TrimUI Brick";
  snprintf(out, n, "Authorization: MediaBrowser Client=\"Kino\", Device=\"%s\", DeviceId=\"%s\", "
           "Version=\"%s\"%s%s%s\r\n", dev, device_id, KINO_VERSION, token[0] ? ", Token=\"" : "", token, token[0] ? "\"" : "");
}

// The download thread's: quitting doesn't wait for the server. By thread id, not _Thread_local: thread-local data moves
// what the Brick's video engine library looks for (android_guard in src/cedar/cedardec.c), and it's software decoding then.
static SDL_atomic_t cert_bad;   // the last request's: 0 fine, 1 not valid on this date, 2 refused (build/ffmpeg-tls.py gives these errors)
int jf_cert_problem(void) { return SDL_AtomicGet(&cert_bad); }

static const AVIOInterruptCB *http_cb; static SDL_threadID http_cb_thread;
static char *http(const char *method, const char *path, const char *body, int *err) {
  char url[2600], hdr[600], *hex = NULL;
  snprintf(url, sizeof url, "%s%s", server, path);
  jf_auth_headers(hdr, sizeof hdr - 30);
  strcat(hdr, "Accept: application/json\r\n");
  AVDictionary *o = NULL;
  av_dict_set(&o, "headers", hdr, 0);
  av_dict_set(&o, "timeout", "8000000", 0);   // µs
  if (!strcmp(method, "DELETE")) av_dict_set(&o, "method", "DELETE", 0);
  if (!strcmp(method, "POST")) {
    if (!body) body = "{}";
    size_t n = strlen(body);
    hex = malloc(2 * n + 1);   // FFmpeg's post_data option is binary: given as hex
    for (size_t i = 0; i < n; i++) snprintf(hex + 2 * i, 3, "%02x", (unsigned char)body[i]);
    av_dict_set(&o, "post_data", hex, 0);
    av_dict_set(&o, "content_type", "application/json", 0);
    av_dict_set(&o, "method", "POST", 0);
  }
  AVIOContext *io = NULL;
  int r = avio_open2(&io, url, AVIO_FLAG_READ, SDL_ThreadID() == http_cb_thread ? http_cb : NULL, &o);
  av_dict_free(&o); free(hex);
  if (err) *err = r;
  SDL_AtomicSet(&cert_bad, r == AVERROR(EKEYEXPIRED) ? 1 : r == AVERROR(EKEYREJECTED) ? 2 : 0);
  static SDL_atomic_t last;   // a lasting outage: one line, not one for every try. The path without its query: that can hold a secret
  if (SDL_AtomicSet(&last, r < 0 ? r : 0) != r && r < 0)
    fprintf(stderr, "jellyfin: %s %.*s: %s (Wi-Fi %s, %d dBm)\n", method, (int)strcspn(path, "?"), path, av_err2str(r),
            wifi_state() == WIFI_OFF ? "off" : "on", wifi_dbm());
  if (r < 0) return NULL;
  size_t len = 0, cap = 8192;
  char *out = malloc(cap);
  for (;;) {
    if (len > 32 << 20) { free(out); avio_closep(&io); if (err) *err = AVERROR_INVALIDDATA; return NULL; }   // no real answer is that long
    if (len + 4096 + 1 > cap) out = realloc(out, cap *= 2);
    int got = avio_read(io, (unsigned char *)out + len, 4096);
    if (got <= 0) break;
    len += got;
  }
  out[len] = 0;
  avio_closep(&io);
  return out;
}

static cJSON *http_json(const char *method, const char *path, const char *body, int *err) {
  char *b = http(method, path, body, err);
  if (!b) return NULL;
  cJSON *j = cJSON_Parse(b);
  free(b);
  return j;
}

static const char *jstr(const cJSON *o, const char *k) { const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k); return cJSON_IsString(v) ? v->valuestring : ""; }
static double jnum(const cJSON *o, const char *k) { const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k); return cJSON_IsNumber(v) ? v->valuedouble : 0; }
static int jbool(const cJSON *o, const char *k) { return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, k)); }

// --- discovery and Quick Connect ------------------------------------------------------------------------------------
int jf_discover(char *out, size_t n) {
  int s = socket(AF_INET, SOCK_DGRAM, 0), on = 1, found = 0;
  if (s < 0) return 0;
  setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
  struct timeval tv = { 1, 500000 };
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  const char *q = "who is JellyfinServer?";
  // 255.255.255.255 can leave by the wrong interface (or none) on some setups: ask each network's own broadcast too
  for (int round = 0; round < 2 && !found; round++) {
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(7359), .sin_addr.s_addr = htonl(INADDR_BROADCAST) };
    sendto(s, q, strlen(q), 0, (struct sockaddr *)&a, sizeof a);
    struct ifaddrs *ifs = NULL;
    if (getifaddrs(&ifs) == 0) {
      for (struct ifaddrs *i = ifs; i; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_BROADCAST)
            && !(i->ifa_flags & IFF_LOOPBACK) && i->ifa_broadaddr) {
          a.sin_addr = ((struct sockaddr_in *)i->ifa_broadaddr)->sin_addr;
          sendto(s, q, strlen(q), 0, (struct sockaddr *)&a, sizeof a);
        }
      freeifaddrs(ifs);
    }
    char buf[2048];
    ssize_t got = recv(s, buf, sizeof buf - 1, 0);
    if (got > 0) {
      buf[got] = 0;
      cJSON *j = cJSON_Parse(buf);
      if (j && *jstr(j, "Address")) { snprintf(out, n, "%s", jstr(j, "Address")); found = 1; }
      cJSON_Delete(j);
    }
  }
  close(s);
  return found;
}

int jf_qc_start(const char *srv, char *code, size_t n) {
  if (srv != server) server_set(srv);
  token[0] = 0;
  cJSON *j = http_json("POST", "/QuickConnect/Initiate", NULL, NULL);
  if (!j && !jf_cert_problem()) j = http_json("GET", "/QuickConnect/Initiate", NULL, NULL);   // servers before 10.9
  int ok = j && *jstr(j, "Secret") && *jstr(j, "Code");
  if (ok) { snprintf(qc_secret, sizeof qc_secret, "%s", jstr(j, "Secret")); snprintf(code, n, "%s", jstr(j, "Code")); }
  cJSON_Delete(j);
  return ok;
}

int jf_qc_poll(void) {
  char p[300];
  snprintf(p, sizeof p, "/QuickConnect/Connect?Secret=%s", qc_secret);
  int err = 0;
  cJSON *j = http_json("GET", p, NULL, &err);
  if (!j) return err == AVERROR_HTTP_NOT_FOUND || err == AVERROR_HTTP_UNAUTHORIZED ? -1 : 0;   // expired, or the network
  int approved = jbool(j, "Authenticated");
  cJSON_Delete(j);
  if (!approved) return 0;
  char body[300];
  snprintf(body, sizeof body, "{\"Secret\":\"%s\"}", qc_secret);
  j = http_json("POST", "/Users/AuthenticateWithQuickConnect", body, NULL);
  cJSON *u = j ? cJSON_GetObjectItemCaseSensitive(j, "User") : NULL;
  int ok = j && *jstr(j, "AccessToken") && u;
  if (ok) {
    snprintf(token, sizeof token, "%s", jstr(j, "AccessToken"));
    snprintf(user_id, sizeof user_id, "%s", jstr(u, "Id"));
    snprintf(user_name, sizeof user_name, "%s", jstr(u, "Name"));
    save();
  }
  cJSON_Delete(j);
  return ok ? 1 : -1;
}

// --- items --------------------------------------------------------------------------------------------------------
static int items_from(cJSON *arr, JfItem **out) {
  int n = cJSON_GetArraySize(arr);
  *out = calloc(n ? n : 1, sizeof **out);
  int k = 0;
  cJSON *o;
  cJSON_ArrayForEach(o, arr) {
    JfItem *it = &(*out)[k++];
    snprintf(it->id, sizeof it->id, "%s", jstr(o, "Id"));
    snprintf(it->name, sizeof it->name, "%s", jstr(o, "Name"));
    snprintf(it->type, sizeof it->type, "%s", jstr(o, "Type"));
    if (*jstr(o, "CollectionType"))   // libraries carry their kind: "CollectionFolder:movies", ":tvshows", ...
      snprintf(it->type, sizeof it->type, "CollectionFolder:%.7s", jstr(o, "CollectionType"));
    snprintf(it->series, sizeof it->series, "%s", jstr(o, "SeriesName"));
    snprintf(it->series_id, sizeof it->series_id, "%s", jstr(o, "SeriesId"));
    it->folder = jbool(o, "IsFolder");
    it->year = (int)jnum(o, "ProductionYear");
    it->index = (int)jnum(o, "IndexNumber");
    it->season = (int)jnum(o, "ParentIndexNumber");
    it->runtime = jnum(o, "RunTimeTicks") / 1e7;
    snprintf(it->added, sizeof it->added, "%.19s", jstr(o, "DateCreated"));   // ISO 8601: sorts as text
    it->has_backdrop = cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(o, "BackdropImageTags")) > 0;
    cJSON *ud = cJSON_GetObjectItemCaseSensitive(o, "UserData");
    if (ud) {
      it->pos = jnum(ud, "PlaybackPositionTicks") / 1e7;
      it->played = jbool(ud, "Played");
      it->unplayed = (int)jnum(ud, "UnplayedItemCount");
    }
  }
  return k;
}

static int list(const char *path, JfItem **out) {
  int err = 0;
  cJSON *j = http_json("GET", path, NULL, &err);
  if (!j) { if (err == AVERROR_HTTP_UNAUTHORIZED) jf_logout(); *out = NULL; return -1; }
  int n = items_from(cJSON_GetObjectItemCaseSensitive(j, "Items"), out);
  cJSON_Delete(j);
  return n;
}

int jf_views(JfItem **out) {
  char p[300];
  snprintf(p, sizeof p, "/Users/%s/Views", user_id);
  JfItem *views; int nv = list(p, &views);
  if (nv < 0) { *out = NULL; return -1; }
  JfItem *tmp;
  snprintf(p, sizeof p, "/Users/%s/Items/Resume?MediaTypes=Video&Limit=1", user_id);
  int nr = list(p, &tmp); free(tmp);
  snprintf(p, sizeof p, "/Shows/NextUp?UserId=%s&Limit=1", user_id);
  int nn = list(p, &tmp); free(tmp);
  int n = nv + (nr > 0) + (nn > 0), k = 0;
  *out = calloc(n ? n : 1, sizeof **out);
  if (nr > 0) { JfItem *it = &(*out)[k++]; snprintf(it->id, sizeof it->id, "resume"); snprintf(it->type, sizeof it->type, "Special");
                snprintf(it->name, sizeof it->name, "Continue watching"); it->folder = 1; }
  if (nn > 0) { JfItem *it = &(*out)[k++]; snprintf(it->id, sizeof it->id, "nextup"); snprintf(it->type, sizeof it->type, "Special");
                snprintf(it->name, sizeof it->name, "Next up"); it->folder = 1; }
  memcpy(*out + k, views, nv * sizeof *views);
  free(views);
  return n;
}

static struct { char type[16]; double start, end; } segs[16];
static int nsegs;
void jf_segments_load(const char *item_id) {
  nsegs = 0;
  char p[200]; snprintf(p, sizeof p, "/MediaSegments/%s", item_id);
  int err = 0; cJSON *j = http_json("GET", p, NULL, &err), *o;
  if (!j) return;   // an older server, or none marked: no skip buttons
  cJSON_ArrayForEach(o, cJSON_GetObjectItemCaseSensitive(j, "Items")) {
    if (nsegs == 16) break;
    double s = jnum(o, "StartTicks") / 1e7, e = jnum(o, "EndTicks") / 1e7;
    if (e - s < 3) continue;   // too short to be worth a button
    snprintf(segs[nsegs].type, sizeof segs[nsegs].type, "%s", jstr(o, "Type"));
    segs[nsegs].start = s; segs[nsegs].end = e; nsegs++;
  }
  cJSON_Delete(j);
}
// Trickplay (Jellyfin 10.9+): pictures through the film the server made, in sheets of TileWidth x TileHeight.
static struct { char item[40], source[40]; int w, h, cols, rows, count, interval; } tp;
void jf_trickplay_load(const char *item_id) {
  tp.count = 0;
  char p[300]; snprintf(p, sizeof p, "/Users/%s/Items?Ids=%s&Fields=Trickplay", user_id, item_id);
  cJSON *j = http_json("GET", p, NULL, NULL);
  cJSON *it = j ? cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(j, "Items"), 0) : NULL;
  cJSON *t = it ? cJSON_GetObjectItemCaseSensitive(it, "Trickplay") : NULL;
  cJSON *src = t && cJSON_IsObject(t) ? t->child : NULL, *res, *pick = NULL;   // the first media source
  if (src) cJSON_ArrayForEach(res, src) {   // the smallest width from 240 up (else the biggest)
    int w = (int)jnum(res, "Width"), pw = pick ? (int)jnum(pick, "Width") : 0;
    if (!pick || (w >= 240 && (pw < 240 || w < pw)) || (pw < 240 && w > pw)) pick = res;
  }
  if (pick && jnum(pick, "Interval") > 0 && jnum(pick, "TileWidth") > 0 && jnum(pick, "TileHeight") > 0) {
    snprintf(tp.item, sizeof tp.item, "%s", item_id); snprintf(tp.source, sizeof tp.source, "%s", src->string);
    tp.w = (int)jnum(pick, "Width"); tp.h = (int)jnum(pick, "Height");
    tp.cols = (int)jnum(pick, "TileWidth"); tp.rows = (int)jnum(pick, "TileHeight");
    tp.interval = (int)jnum(pick, "Interval"); tp.count = (int)jnum(pick, "ThumbnailCount");
    if (tp.w < 1 || tp.w > 4096 || tp.h < 1 || tp.h > 4096 || tp.cols < 1 || tp.cols > 100 || tp.rows < 1 || tp.rows > 100 || tp.interval < 1) tp.count = 0;
  }
  cJSON_Delete(j);
}
int jf_trickplay(const char *item_id, double t, char *url, size_t n, int *x, int *y, int *w, int *h, double *at) {
  if (tp.count <= 0 || strcmp(item_id, tp.item)) return 0;
  int i = (int)(t * 1000 / tp.interval), per = tp.cols * tp.rows;
  if (i < 0) i = 0;
  if (i >= tp.count) i = tp.count - 1;
  snprintf(url, n, "%s/Videos/%s/Trickplay/%d/%d.jpg?MediaSourceId=%s", server, item_id, tp.w, i / per, tp.source);
  *x = i % per % tp.cols * tp.w; *y = i % per / tp.cols * tp.h; *w = tp.w; *h = tp.h;
  *at = i * tp.interval / 1000.0;
  return 1;
}

int jf_segment(int i, const char **type, double *start, double *end) {
  if (i < 0 || i >= nsegs) return 0;
  *type = segs[i].type; *start = segs[i].start; *end = segs[i].end;
  return 1;
}

int jf_next_episode(const JfItem *cur, JfItem *next) {
  if (!*cur->series_id) return 0;
  char p[400]; JfItem *eps;
  snprintf(p, sizeof p, "/Shows/%s/Episodes?UserId=%s&StartItemId=%s&Limit=2&Fields=Overview,BackdropImageTags,SeriesName,ProductionYear",
           cur->series_id, user_id, cur->id);
  int n = list(p, &eps);
  if (n < 0) return -1;
  int found = n >= 2 && strcmp(eps[1].id, cur->id) && !strcmp(eps[0].id, cur->id);
  if (found) *next = eps[1];
  free(eps);
  return found;
}

int jf_children(const char *parent_id, const char *parent_type, JfItem **out) {
  int episodes = !strcmp(parent_type, "Season") || !strcmp(parent_type, "Series");
  char p[500];
  const char *fields = "Fields=Overview,BackdropImageTags,SeriesName,ProductionYear";
  if (!strcmp(parent_id, "resume")) {
    snprintf(p, sizeof p, "/Users/%s/Items/Resume?MediaTypes=Video&Limit=50&%s", user_id, fields);
    return list(p, out);
  }
  if (!strcmp(parent_id, "nextup")) {
    snprintf(p, sizeof p, "/Shows/NextUp?UserId=%s&Limit=50&%s", user_id, fields);
    return list(p, out);
  }
  // Film and series libraries: every film / series in them (as the Jellyfin apps show), not the raw folders.
  const char *kind = strstr(parent_type, ":movies") ? "Movie" : strstr(parent_type, ":tvshow") ? "Series" : NULL;
  if (kind) {
    snprintf(p, sizeof p, "/Users/%s/Items?ParentId=%s&Recursive=true&IncludeItemTypes=%s&Fields=BackdropImageTags,"
             "ProductionYear,DateCreated&SortBy=SortName&SortOrder=Ascending&Limit=2000", user_id, parent_id, kind);
    return list(p, out);
  }
  snprintf(p, sizeof p, "/Users/%s/Items?ParentId=%s&Fields=Overview,BackdropImageTags,SeriesName,ProductionYear"
           "&SortBy=%s&SortOrder=Ascending&Limit=1000", user_id, parent_id,
           episodes ? "ParentIndexNumber,IndexNumber,SortName" : "IsFolder,SortName");
  return list(p, out);
}

void jf_stream_url(const JfItem *it, char *out, size_t n) {
  snprintf(out, n, "%s/Videos/%s/stream?static=true&MediaSourceId=%s&DeviceId=%s&api_key=%s", server, it->id, it->id,
           device_id, token);
}

// What the Brick plays as it is: the video engine does H.264 and 8-bit HEVC up to 1080p; mpv plays any sound
// (mixed down to stereo). Everything else the server turns into H.264 + stereo AAC over HLS.
static const char *DEVICE_PROFILE =
  "{\"MaxStreamingBitrate\":12000000,\"MaxStaticBitrate\":40000000,\"MusicStreamingTranscodingBitrate\":192000,"
  "\"DirectPlayProfiles\":[{\"Type\":\"Video\",\"Container\":\"mkv,mp4,m4v,mov,webm,avi,ts,m2ts\","
  "\"VideoCodec\":\"h264,hevc\",\"AudioCodec\":\"aac,mp3,ac3,eac3,dts,flac,opus,vorbis,truehd,pcm_s16le,mp2\"}],"
  "\"TranscodingProfiles\":[{\"Type\":\"Video\",\"Container\":\"ts\",\"VideoCodec\":\"h264\","
  "\"AudioCodec\":\"aac\",\"Protocol\":\"hls\",\"Context\":\"Streaming\",\"MaxAudioChannels\":\"2\","
  "\"BreakOnNonKeyFrames\":true,\"MinSegments\":1}],"
  "\"CodecProfiles\":["
  "{\"Type\":\"Video\",\"Codec\":\"hevc\",\"Conditions\":["
  "{\"Condition\":\"LessThanEqual\",\"Property\":\"VideoBitDepth\",\"Value\":\"8\",\"IsRequired\":true},"
  "{\"Condition\":\"LessThanEqual\",\"Property\":\"Width\",\"Value\":\"1920\",\"IsRequired\":true},"
  "{\"Condition\":\"EqualsAny\",\"Property\":\"VideoRangeType\",\"Value\":\"SDR\",\"IsRequired\":true}]},"
  "{\"Type\":\"Video\",\"Codec\":\"h264\",\"Conditions\":["
  "{\"Condition\":\"LessThanEqual\",\"Property\":\"VideoBitDepth\",\"Value\":\"8\",\"IsRequired\":true},"
  "{\"Condition\":\"LessThanEqual\",\"Property\":\"Width\",\"Value\":\"1920\",\"IsRequired\":true},"
  "{\"Condition\":\"EqualsAny\",\"Property\":\"VideoRangeType\",\"Value\":\"SDR\",\"IsRequired\":true}]}],"
  "\"SubtitleProfiles\":[{\"Format\":\"srt\",\"Method\":\"External\"},{\"Format\":\"ass\",\"Method\":\"External\"},"
  "{\"Format\":\"subrip\",\"Method\":\"Embed\"},{\"Format\":\"ass\",\"Method\":\"Embed\"},"
  "{\"Format\":\"pgssub\",\"Method\":\"Embed\"},{\"Format\":\"dvdsub\",\"Method\":\"Embed\"}]}";

#define SMALL_BPS 2000000   // a small download, picture and sound together: the most the server may use

int jf_audio_want = -1;
char jf_audio_prefer[16];
static struct { int index; char code[4]; } auds[16];
static int nauds, aud_now = -1;
int jf_audio_count(void) { return nauds; }
int jf_audio(int i, int *index, const char **code) {
  if (i < 0 || i >= nauds) return 0;
  *index = auds[i].index; *code = auds[i].code; return 1;
}
int jf_audio_now(void) { return aud_now; }
int jf_converting(void) { return !strcmp(play_method, "Transcode"); }

static void set_audio(char *url, size_t n, int track) {
  char *q = strstr(url, "AudioStreamIndex=");
  if (q) {
    char *end = q + 17; while (*end >= '0' && *end <= '9') end++;
    char rest[1200]; snprintf(rest, sizeof rest, "%s", end);
    snprintf(q, n - (size_t)(q - url), "AudioStreamIndex=%d%s", track, rest);
  } else { size_t l = strlen(url); snprintf(url + l, n - l, "%sAudioStreamIndex=%d", strchr(url, '?') ? "&" : "?", track); }
}

int jf_playback(const JfItem *it, char *out, size_t n, int max_bps) {
  char path[300], *body = malloc(strlen(DEVICE_PROFILE) + 300);
  // A converter still running for the last stream (a reconnect asks for a fresh one while the old is open): stop it
  // first, or the server runs two and the new one takes far longer to start
  if (play_session[0] && !strcmp(play_method, "Transcode")) {
    snprintf(path, sizeof path, "/Videos/ActiveEncodings?DeviceId=%s&PlaySessionId=%s", device_id, play_session);
    char *b = http("DELETE", path, NULL, NULL); free(b);
  }
  snprintf(path, sizeof path, "/Items/%s/PlaybackInfo?UserId=%s", it->id, user_id);
  cJSON *j = NULL;
  int ask = jf_audio_want;   // -1: the server's pick (first pass), then maybe once more for the preferred language
  for (int pass = 0; pass < 2; pass++) {
    char aud[48] = "";
    if (ask >= 0) snprintf(aud, sizeof aud, "\"AudioStreamIndex\":%d,", ask);
    sprintf(body, "{\"DeviceProfile\":%s,\"MaxStreamingBitrate\":%d,\"EnableDirectPlay\":true,%s"
            "\"EnableDirectStream\":true,\"EnableTranscoding\":true,\"AllowVideoStreamCopy\":true,"
            "\"AllowAudioStreamCopy\":false,\"AutoOpenLiveStream\":true}", DEVICE_PROFILE, max_bps, aud);
    if (j) cJSON_Delete(j);
    j = http_json("POST", path, body, NULL);
    if (!j) break;
    // its sound tracks, and which one this stream would carry
    cJSON *src = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(j, "MediaSources"), 0), *a;
    nauds = 0; aud_now = src ? (int)jnum(src, "DefaultAudioStreamIndex") : -1;
    cJSON_ArrayForEach(a, src ? cJSON_GetObjectItemCaseSensitive(src, "MediaStreams") : NULL) {
      if (strcmp(jstr(a, "Type"), "Audio") || nauds == 16) continue;
      const char *c = lang_code(jstr(a, "Language")); if (!c) c = lang_code(jstr(a, "DisplayTitle"));
      auds[nauds].index = (int)jnum(a, "Index"); snprintf(auds[nauds].code, sizeof auds[nauds].code, "%s", c ? c : ""); nauds++;
    }
    if (ask >= 0) { aud_now = ask; break; }
    // a converted stream has only the one track: ask again for the preferred language when the server picked another
    int conv = src && !jbool(src, "SupportsDirectPlay") && *jstr(src, "TranscodingUrl"), want = -1;
    char pref[16]; snprintf(pref, sizeof pref, "%s", jf_audio_prefer);
    for (char *t = strtok(pref, ","); t && want < 0; t = strtok(NULL, ","))
      for (int i = 0; i < nauds && want < 0; i++) if (!strcmp(auds[i].code, t)) want = auds[i].index;
    if (!conv || want < 0 || want == aud_now) break;
    ask = want;
  }
  free(body);
  play_session[0] = 0;
  snprintf(play_method, sizeof play_method, "DirectPlay");
  if (!j) { nsubs = nauds = 0; aud_now = -1; jf_stream_url(it, out, n); return 0; }   // no answer: not the last film's tracks
  snprintf(play_session, sizeof play_session, "%s", jstr(j, "PlaySessionId"));
  cJSON *ms = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(j, "MediaSources"), 0);
  int how = 1;
  nsubs = 0;
  cJSON *st;
  cJSON_ArrayForEach(st, ms ? cJSON_GetObjectItemCaseSensitive(ms, "MediaStreams") : NULL) {   // subtitle files
    if (strcmp(jstr(st, "Type"), "Subtitle") || strcmp(jstr(st, "DeliveryMethod"), "External") || !*jstr(st, "DeliveryUrl")) continue;
    if (nsubs == 12) break;
    Sub *b = &subs[nsubs++];
    const char *u = jstr(st, "DeliveryUrl");
    snprintf(b->url, sizeof b->url, "%s%s%s", strncmp(u, "http", 4) ? server : "", u,
             strstr(u, "api_key=") ? "" : strchr(u, '?') ? "&api_key=" : "?api_key=");
    if (!strstr(u, "api_key=")) { size_t l = strlen(b->url); snprintf(b->url + l, sizeof b->url - l, "%s", token); }
    snprintf(b->title, sizeof b->title, "%s", *jstr(st, "DisplayTitle") ? jstr(st, "DisplayTitle") : jstr(st, "Title"));
    snprintf(b->lang, sizeof b->lang, "%s", jstr(st, "Language"));
  }
  if (ms && !jbool(ms, "SupportsDirectPlay") && *jstr(ms, "TranscodingUrl")) {
    snprintf(out, n, "%s%s", server, jstr(ms, "TranscodingUrl"));
    snprintf(play_method, sizeof play_method, "Transcode");
    how = 2;
    // The sound track is set in the stream's address: the server converts what the address says (the
    // AudioStreamIndex in the request above didn't always reach it), so a chosen track is certain.
    if (aud_now >= 0) {
      set_audio(out, n, aud_now);
      fprintf(stderr, "jellyfin: converted stream with sound track %d\n", aud_now);
    }
  } else {
    jf_stream_url(it, out, n);
    if (ms && *jstr(ms, "Id")) {   // the media source may differ from the item (versions)
      char *q = strstr(out, "MediaSourceId=");
      if (q) { char rest[400]; char *amp = strchr(q, '&'); snprintf(rest, sizeof rest, "%s", amp ? amp : "");
               snprintf(q, n - (q - out), "MediaSourceId=%s%s", jstr(ms, "Id"), rest); }
    }
  }
  cJSON_Delete(j);
  return how;
}

int jf_subtitle(int i, const char **url, const char **title, const char **lang) {
  if (i < 0 || i >= nsubs) return 0;
  *url = subs[i].url; *title = subs[i].title; *lang = subs[i].lang;
  return 1;
}

static void use_cb(const AVIOInterruptCB *cb) { if (cb) { http_cb = cb; http_cb_thread = SDL_ThreadID(); } }
static int file_err(int err) {
  return err == AVERROR_HTTP_UNAUTHORIZED ? JF_FILE_LOGIN : err == AVERROR_HTTP_NOT_FOUND || err == AVERROR_HTTP_FORBIDDEN ? JF_FILE_GONE : JF_FILE_NOANSWER;
}
// Subtitles to keep next to a download. in_film: also the text ones inside the film, that a small copy doesn't carry.
// The languages chosen in Options first: some films have forty.
static void file_subs(const cJSON *ms, JfFile *f, int in_film) {
  const char *pref[2] = { settings.prefer1, settings.prefer2 };
  const int max = (int)(sizeof f->subs / sizeof *f->subs);
  f->nsubs = 0;
  for (int pass = 0; pass < 3; pass++) {
    const cJSON *st;
    cJSON_ArrayForEach(st, cJSON_GetObjectItemCaseSensitive(ms, "MediaStreams")) {
      if (strcmp(jstr(st, "Type"), "Subtitle") || !*jstr(st, "DeliveryUrl") || f->nsubs == max) continue;
      if (in_film ? strcmp(jstr(st, "DeliveryMethod"), "External") != 0 : !jbool(st, "IsExternal")) continue;
      const char *u = jstr(st, "DeliveryUrl"), *q = strchr(u, '?'), *d = NULL, *lang = lang_code(jstr(st, "Language"));
      int rank = 2;
      for (int i = 1; i >= 0; i--) if (*pref[i] && lang && !strcmp(lang, pref[i])) rank = i;
      if (rank != pass) continue;
      for (const char *x = u; *x && x != q; x++) if (*x == '.') d = x;
      if (!d) continue;
      snprintf(f->subs[f->nsubs].ext, sizeof f->subs[0].ext, "%.*s", (int)(q ? q - d - 1 : (long)strlen(d + 1)), d + 1);
      snprintf(f->subs[f->nsubs].lang, sizeof f->subs[0].lang, "%s", lang ? lang : "");
      snprintf(f->subs[f->nsubs].url, sizeof f->subs[0].url, "%s%s", strncmp(u, "http", 4) ? server : "", u);
      f->nsubs++;
    }
  }
}
static int pick_audio(const cJSON *ms) {   // the track jf_playback would take
  char pref[16]; snprintf(pref, sizeof pref, "%s", jf_audio_prefer);
  for (char *t = strtok(pref, ","); t; t = strtok(NULL, ",")) {
    const cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(ms, "MediaStreams")) {
      if (strcmp(jstr(a, "Type"), "Audio")) continue;
      const char *c = lang_code(jstr(a, "Language")); if (!c) c = lang_code(jstr(a, "DisplayTitle"));
      if (c && !strcmp(c, t)) return (int)jnum(a, "Index");
    }
  }
  return cJSON_GetObjectItemCaseSensitive(ms, "DefaultAudioStreamIndex") ? (int)jnum(ms, "DefaultAudioStreamIndex") : -1;
}

int jf_file(const char *item_id, JfFile *f, const AVIOInterruptCB *cb) {
  memset(f, 0, sizeof *f);
  if (!jf_logged_in()) return JF_FILE_LOGIN;
  char path[300], *body = malloc(strlen(DEVICE_PROFILE) + 300); int err = 0;
  snprintf(path, sizeof path, "/Items/%s/PlaybackInfo?UserId=%s", item_id, user_id);
  // no limit on the bitrate: it comes from the card later. Direct streams off: as it is, or converted
  sprintf(body, "{\"DeviceProfile\":%s,\"MaxStreamingBitrate\":1000000000,\"EnableDirectPlay\":true,"
          "\"EnableDirectStream\":false,\"EnableTranscoding\":true}", DEVICE_PROFILE);
  char *lim = strstr(body, "\"MaxStreamingBitrate\":12000000,\"MaxStaticBitrate\":40000000"), one[] = "\"MaxStreamingBitrate\":999999999,\"MaxStaticBitrate\":999999999";
  char *big = malloc(strlen(body) + sizeof one);
  if (lim) sprintf(big, "%.*s%s%s", (int)(lim - body), body, one, lim + strlen("\"MaxStreamingBitrate\":12000000,\"MaxStaticBitrate\":40000000"));
  else strcpy(big, body);
  use_cb(cb);
  cJSON *j = http_json("POST", path, big, &err);
  free(body); free(big);
  if (!j) return file_err(err);
  cJSON *ms = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(j, "MediaSources"), 0);
  int r = !ms ? JF_FILE_GONE : jbool(ms, "SupportsDirectPlay") && jnum(ms, "Size") > 0 ? JF_FILE_OK : JF_FILE_CONVERT;
  if (ms) {
    f->size = (long long)jnum(ms, "Size");
    f->small = (long long)(jnum(ms, "RunTimeTicks") / 1e7 * SMALL_BPS / 8 * 1.03);   // 1.03: what a .ts adds
    f->audio = pick_audio(ms);
    snprintf(f->url, sizeof f->url, "%s/Videos/%s/stream?static=true&MediaSourceId=%s", server, item_id, *jstr(ms, "Id") ? jstr(ms, "Id") : item_id);
    const char *c = jstr(ms, "Container");   // "mkv", or FFmpeg's "mov,mp4,m4a,3gp,3g2,mj2"
    snprintf(f->ext, sizeof f->ext, "%s", strstr(c, "mp4") ? "mp4" : !strcmp(c, "matroska") || !*c || strlen(c) > 5 || strchr(c, ',') ? "mkv" : !strcmp(c, "mpegts") ? "ts" : c);
    file_subs(ms, f, 0);
  }
  cJSON_Delete(j);
  return r;
}

static char *joined(const char *base, const char *rel) {   // rel as a playlist gives it, from the playlist's own path
  size_t dir = strcspn(base, "?"); while (dir && base[dir - 1] != '/') dir--;
  char *o = malloc(strlen(base) + strlen(rel) + 1);
  if (*rel == '/') strcpy(o, rel); else sprintf(o, "%.*s%s", (int)dir, base, rel);
  return o;
}
static int playlist(char *text, char **line, int max) {   // its lines that aren't "#..."; cuts the text up
  int n = 0; char *sv = NULL;
  for (char *l = strtok_r(text, "\r\n", &sv); l; l = strtok_r(NULL, "\r\n", &sv)) if (*l != '#') { if (n < max) line[n] = l; n++; }
  return n < max ? n : max;
}
// The list counts whole frames a piece (3.003 s at 23.976 fps), the converter cuts at whole seconds (3, 6, 9...). By the list
// a converter that starts later in the film would start too late (1.9 s after half an hour), and the film's end (3.6 s of an
// hour) isn't in it. So: each piece's real start, and as many as there are. Addresses without a start stay as they are.
static void real_starts(JfSmall *s, const double *len) {
  static const char KEY[] = "runtimeTicks=";
  int n = s->n, sec = n > 1 ? (int)(len[0] + .0005) : 0; double all = 0;
  if (sec < 1 || len[0] - sec > .2) return;
  for (int i = 0; i < n; i++) { all += len[i]; if ((i < n - 1 && fabs(len[i] - len[0]) > .0005) || !strstr(s->piece[i], KEY)) return; }
  int real = (int)ceil(all / sec - .01);
  if (real < n || real > n + n / 10 + 1) return;
  const char *one = s->piece[0], *q = strchr(one, '?'), *name = q, *key = strstr(one, KEY) + sizeof KEY - 1;
  while (name && name > one && name[-1] != '/') name--;
  if (!q || key < q || strncmp(name, "0.", 2)) return;
  const char *rest = key + strspn(key, "0123456789");
  size_t l = strlen(one) + 40;
  char **np = calloc((size_t)real, sizeof *np); if (!np) return;
  for (int i = 0; i < real; i++) {
    np[i] = malloc(l);
    snprintf(np[i], l, "%.*s%d%.*s%lld%s", (int)(name - one), one, i, (int)(key - name - 1), name + 1, (long long)i * sec * 10000000, rest);
  }
  for (int i = 0; i < n; i++) free(s->piece[i]);
  free(s->piece); s->piece = np; s->n = real; s->listed = n;
}
int jf_small_open(const char *item_id, int audio, JfSmall *s, JfFile *f, const AVIOInterruptCB *cb) {
  memset(s, 0, sizeof *s);
  if (!jf_logged_in()) return JF_FILE_LOGIN;
  char path[300], aud[48] = "", body[2000]; int err = 0;
  if (audio >= 0) snprintf(aud, sizeof aud, "\"AudioStreamIndex\":%d,", audio);
  snprintf(path, sizeof path, "/Items/%s/PlaybackInfo?UserId=%s", item_id, user_id);
  // SubtitleStreamIndex -1 and subtitles as files: or the server draws them into the picture
  snprintf(body, sizeof body, "{\"SubtitleStreamIndex\":-1,%s\"MaxStreamingBitrate\":%d,\"EnableDirectPlay\":false,\"EnableDirectStream\":false,"
    "\"EnableTranscoding\":true,\"AllowVideoStreamCopy\":false,\"AllowAudioStreamCopy\":false,\"DeviceProfile\":{\"MaxStreamingBitrate\":%d,"
    "\"DirectPlayProfiles\":[],\"TranscodingProfiles\":[{\"Type\":\"Video\",\"Container\":\"ts\",\"VideoCodec\":\"h264\",\"AudioCodec\":\"aac\","
    "\"Protocol\":\"hls\",\"Context\":\"Streaming\",\"MaxAudioChannels\":\"2\",\"MinSegments\":1}],"
    "\"CodecProfiles\":[{\"Type\":\"Video\",\"Codec\":\"h264\",\"Conditions\":["
    "{\"Condition\":\"LessThanEqual\",\"Property\":\"Width\",\"Value\":\"1280\",\"IsRequired\":true},"
    "{\"Condition\":\"LessThanEqual\",\"Property\":\"VideoBitDepth\",\"Value\":\"8\",\"IsRequired\":true},"
    "{\"Condition\":\"EqualsAny\",\"Property\":\"VideoRangeType\",\"Value\":\"SDR\",\"IsRequired\":true},"
    "{\"Condition\":\"NotEquals\",\"Property\":\"IsInterlaced\",\"Value\":\"true\",\"IsRequired\":false}]}],"
    "\"SubtitleProfiles\":[{\"Format\":\"srt\",\"Method\":\"External\"},{\"Format\":\"ass\",\"Method\":\"External\"}]}}", aud, SMALL_BPS, SMALL_BPS);
  use_cb(cb);
  cJSON *j = http_json("POST", path, body, &err);
  if (!j) return file_err(err);
  cJSON *ms = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(j, "MediaSources"), 0);
  char *master = NULL;
  if (ms && *jstr(ms, "TranscodingUrl")) {
    size_t l = strlen(jstr(ms, "TranscodingUrl")) + 40;
    master = malloc(l); snprintf(master, l, "%s", jstr(ms, "TranscodingUrl"));
    if (audio >= 0) set_audio(master, l, audio);   // see jf_playback
  }
  int r = !ms ? JF_FILE_GONE : !master ? JF_FILE_CONVERT : JF_FILE_NOANSWER;
  snprintf(s->session, sizeof s->session, "%s", jstr(j, "PlaySessionId"));
  if (ms) file_subs(ms, f, 1);
  cJSON_Delete(j);
  char *text = master ? http("GET", master, NULL, &err) : NULL, *one = NULL, *main_ = NULL, *list = NULL;
  if (text && playlist(text, &one, 1)) main_ = joined(master, one);
  free(text);
  if (main_ && (list = http("GET", main_, NULL, &err))) {
    int max = 0; for (const char *c = list; *c; c++) max += *c == '\n';
    int whole = strstr(list, "#EXT-X-ENDLIST") != NULL;
    double *len = calloc((size_t)max + 1, sizeof *len); int lens = 0;
    for (const char *c = list; (c = strstr(c, "#EXTINF:")) && lens < max; c += 8) len[lens++] = strtod(c + 8, NULL);
    s->piece = calloc((size_t)max + 1, sizeof *s->piece);
    s->n = playlist(list, s->piece, max + 1);
    for (int i = 0; i < s->n; i++) {   // to whole addresses
      char *p = joined(main_, s->piece[i]); size_t l = strlen(server) + strlen(p) + 1;
      s->piece[i] = malloc(l); snprintf(s->piece[i], l, "%s%s", server, p); free(p);
    }
    s->listed = s->n;
    if (lens == s->n) real_starts(s, len);
    free(len);
    if (whole && s->n) r = JF_FILE_OK;   // else it broke off on the way
  }
  free(main_); free(master); free(list);
  if (r != JF_FILE_OK) jf_small_close(s);
  return r;
}

static Uint32 close_by;
static int too_long(void *u) { (void)u; return (Sint32)(SDL_GetTicks() - close_by) > 0; }
void jf_small_close(JfSmall *s) {
  if (*s->session) {   // also when quitting, or when the film to watch waits for the server: a moment, not longer
    static const AVIOInterruptCB soon = { too_long, NULL };
    char p[300]; snprintf(p, sizeof p, "/Videos/ActiveEncodings?DeviceId=%s&PlaySessionId=%s", device_id, s->session);
    close_by = SDL_GetTicks() + 1500;
    use_cb(&soon); free(http("DELETE", p, NULL, NULL));
  }
  for (int i = 0; i < s->n; i++) free(s->piece[i]);
  free(s->piece); memset(s, 0, sizeof *s);
}

void jf_cover_url(const char *item_id, char *out, size_t n) {
  snprintf(out, n, "%s/Items/%s/Images/Primary?fillWidth=400&fillHeight=600&quality=90", server, item_id);
}

void jf_poster_url(const JfItem *it, int w, int h, char *out, size_t n) {
  snprintf(out, n, "%s/Items/%s/Images/Primary?fillWidth=%d&fillHeight=%d&quality=85", server, it->id, w, h);
}

void jf_image_url(const JfItem *it, int w, int h, char *out, size_t n) {
  const char *kind = it->has_backdrop && strcmp(it->type, "Episode") ? "Backdrop" : "Primary";
  snprintf(out, n, "%s/Items/%s/Images/%s?fillWidth=%d&fillHeight=%d&quality=85", server, it->id, kind, w, h);
}

// --- playback reports -----------------------------------------------------------------------------------------------
typedef struct { int what; char id[40]; double pos; int paused; char session[80], method[16]; } Report;
static int report_thread(void *u) {
  Report *r = u;
  static const char *paths[3] = { "/Sessions/Playing", "/Sessions/Playing/Progress", "/Sessions/Playing/Stopped" };
  char body[300];
  snprintf(body, sizeof body, "{\"ItemId\":\"%s\",\"MediaSourceId\":\"%s\",\"PositionTicks\":%lld,\"IsPaused\":%s,"
           "\"PlayMethod\":\"%s\",\"PlaySessionId\":\"%s\",\"CanSeek\":true}", r->id, r->id, (long long)(r->pos * 1e7),
           r->paused ? "true" : "false", r->method, r->session);
  char *b = http("POST", paths[r->what], body, NULL);
  free(b);
  if (r->what == 2 && r->session[0]) {   // stop the server's transcoder for this session too
    char p[300]; snprintf(p, sizeof p, "/Videos/ActiveEncodings?DeviceId=%s&PlaySessionId=%s", device_id, r->session);
    int e = 0;
    b = http("DELETE", p, NULL, &e); free(b);
    fprintf(stderr, "jf: stopped %.8s…, converter off: %s (%d)\n", r->session, e >= 0 ? "ok" : "refused", e);
  }
  free(r);
  return 0;
}

int jf_tell_pos(const char *item_id, double pos, const AVIOInterruptCB *cb) {
  char p[200], body[200]; int err = 0;
  use_cb(cb);
  snprintf(p, sizeof p, "/Users/%s/Items/%s", user_id, item_id);
  cJSON *j = http_json("GET", p, NULL, &err);
  if (!j) return err == AVERROR_HTTP_NOT_FOUND || err == AVERROR_HTTP_BAD_REQUEST || err == AVERROR_HTTP_FORBIDDEN;   // the rest needn't wait for it
  const cJSON *ud = cJSON_GetObjectItemCaseSensitive(j, "UserData");
  int further = !ud || jbool(ud, "Played") || (pos >= 0 && jnum(ud, "PlaybackPositionTicks") / 1e7 >= pos);
  cJSON_Delete(j);
  if (further) return 1;
  char *b;
  if (pos < 0) {
    snprintf(p, sizeof p, "/Users/%s/PlayedItems/%s", user_id, item_id);
    b = http("POST", p, NULL, NULL);
  } else {   // as if played just now: that also puts it first in "Continue watching"
    snprintf(body, sizeof body, "{\"ItemId\":\"%s\",\"MediaSourceId\":\"%s\",\"PositionTicks\":%lld}", item_id, item_id, (long long)(pos * 1e7));
    b = http("POST", "/Sessions/Playing", body, NULL);
    if (b) { free(b); b = http("POST", "/Sessions/Playing/Stopped", body, NULL); }
  }
  int ok = b != NULL;
  free(b);
  return ok;
}

// jf_report, done before returning: quitting Kino, where a report on its own thread would die with the program
void jf_report_now(int what, const char *item_id, double pos) {
  if (!jf_logged_in() || what < 0 || what > 2) return;
  Report *r = calloc(1, sizeof *r);
  r->what = what; r->pos = pos;
  snprintf(r->id, sizeof r->id, "%s", item_id);
  snprintf(r->session, sizeof r->session, "%s", play_session);
  snprintf(r->method, sizeof r->method, "%s", play_method);
  report_thread(r);   // frees r
}

void jf_report(int what, const char *item_id, double pos, int paused) {
  if (!jf_logged_in() || what < 0 || what > 2) return;
  Report *r = calloc(1, sizeof *r);
  r->what = what; r->pos = pos; r->paused = paused;
  snprintf(r->id, sizeof r->id, "%s", item_id);
  snprintf(r->session, sizeof r->session, "%s", play_session);
  snprintf(r->method, sizeof r->method, "%s", play_method);
  SDL_Thread *t = SDL_CreateThread(report_thread, "jf-report", r);
  if (t) SDL_DetachThread(t); else free(r);
}
