// Jellyfin on the home network: find the server, log in with Quick Connect, list libraries and items, stream,
// and tell the server how far you got. Every call blocks (network), so the app runs them on a worker thread.
// The plan is in docs/JELLYFIN.md.
#pragma once
#include <stddef.h>

typedef struct {
  char id[40], name[160], type[32];   // Movie, Series, Season, Episode, Folder, BoxSet, CollectionFolder:movies, ...
  char series[120];                   // episodes: the series name
  char series_id[40];                 // episodes: the series' id (for the next episode)
  int folder;                         // has children
  int year, index, season;            // production year; episode / season numbers
  double runtime, pos;                // seconds; resume position from the server
  int played, unplayed;               // seen; unwatched episodes under a series/season
  int has_backdrop;
  char added[20];                     // when it came to the server, "2026-11-02T18:40:11" (films and series)
} JfItem;

int jf_load(const char *user_dir);     // reads the saved login; 1 when logged in
void jf_reload(void);                  // the saved login again, after trying another server
int jf_logged_in(void);
const char *jf_user_name(void);
void jf_logout(void);

int jf_discover(char *server, size_t n);           // asks the LAN (UDP 7359); 1 when a server answered
const char *jf_saved_server(void);                 // jellyfin.txt's server= (last login, or written by hand), or ""
// Quick Connect: start shows a 6-digit code for the user to approve in the Jellyfin app or web UI.
int jf_qc_start(const char *server, char *code, size_t n);
int jf_cert_problem(void);                         // https: the last request's certificate: 0 fine, 1 not valid on this date (or the clock is wrong), 2 not trusted
int jf_qc_poll(void);                              // 1 approved and logged in (saved), 0 not yet, -1 failed

// The Jellyfin root: "Continue watching" and "Next up" (when not empty, ids "resume"/"nextup", type "Special"),
// then the user's libraries. Returns the count (-1 on error).
int jf_views(JfItem **out);
int jf_children(const char *parent_id, const char *parent_type, JfItem **out);
void jf_stream_url(const JfItem *it, char *out, size_t n);
// Asks the server how to play it on the Brick (direct play, or transcoded to H.264/AAC HLS). Fills the url to
// play; returns 1 direct, 2 transcoded, 0 failed. max_bps: above it the server converts to a smaller stream.
// The play session is kept for the playback reports.
int jf_playback(const JfItem *it, char *out, size_t n, int max_bps);
// Its sound tracks (from the same answer). A converted stream carries only one: jf_playback asks for jf_audio_want's
// server index when it's >= 0, else the first track in jf_audio_prefer's languages ("nor,eng"), else the server's pick.
extern int jf_audio_want;
extern char jf_audio_prefer[16];
int jf_audio_count(void);
int jf_audio(int i, int *index, const char **code);   // code: lang.c code or ""
int jf_audio_now(void);                                // the server index in this stream
int jf_converting(void);                               // 1: the server converts this stream (one sound track)
// Subtitle files the server offers for what jf_playback just set up (next to the video, or text tracks a
// transcode can't carry): i from 0 until it returns 0.
int jf_subtitle(int i, const char **url, const char **title, const char **lang);
void jf_poster_url(const JfItem *it, int w, int h, char *out, size_t n);   // 2:3 cover for the grid
// The episode after cur in its series (the server's order: seasons, then episode numbers). 1 found, 0 none, -1 failed.
int jf_next_episode(const JfItem *cur, JfItem *next);
// Media segments the server marked in an item (Jellyfin 10.10+: Intro, Recap, Outro, Preview, Commercial), fetched
// with jf_segments_load (on the worker, after jf_playback); jf_segment gives them out from i = 0 until it returns 0.
void jf_segments_load(const char *item_id);
int jf_segment(int i, const char **type, double *start, double *end);
// Trickplay pictures the server made for an item (none on most servers until turned on): load on the worker after
// jf_playback; jf_trickplay gives the sheet's URL for time t, the picture's place in it, and the time it shows.
void jf_trickplay_load(const char *item_id);
int jf_trickplay(const char *item_id, double t, char *url, size_t n, int *x, int *y, int *w, int *h, double *at);
void jf_auth_headers(char *out, size_t n);   // "Authorization: ...\r\n" for requests made elsewhere (FFmpeg)
void jf_image_url(const JfItem *it, int w, int h, char *out, size_t n);   // 16:9 picture for the detail card
// Playback reports: what 0 = started, 1 = progress, 2 = stopped. Runs on its own thread, returns at once.
void jf_report(int what, const char *item_id, double pos, int paused);
void jf_report_now(int what, const char *item_id, double pos);   // waits for it (quitting): stopped, converter off
// The film's own file, for a download (download.c): its size, kind and separate subtitle files. Leaves what jf_playback
// set up for the film playing alone, so it can run at the same time. cb: gives up when it says so (NULL: never).
typedef struct {
  char url[600], ext[8];
  long long size, small;     // the file itself; at most this when the server makes it small (0: length not known)
  int audio;                 // small carries one sound track: the server's index of it (jf_audio_prefer), -1 its pick
  int nsubs;
  struct { char url[600], lang[8], ext[8]; } subs[8];
} JfFile;
enum { JF_FILE_OK = 1, JF_FILE_CONVERT, JF_FILE_GONE, JF_FILE_LOGIN, JF_FILE_NOANSWER };   // CONVERT: Kino can't play it as it is
struct AVIOInterruptCB;
int jf_file(const char *item_id, JfFile *out, const struct AVIOInterruptCB *cb);
// The same film made small by the server while it's fetched (H.264 up to 720p, stereo, 2 Mbit/s): n pieces of a few
// seconds, that put after each other are one .ts file. JF_FILE_OK, or as jf_file (CONVERT: the server won't).
typedef struct { char session[80], **piece; int n, listed; } JfSmall;   // piece: whole addresses; listed: how many the server knows of itself
int jf_small_open(const char *item_id, int audio, JfSmall *s, JfFile *subs, const struct AVIOInterruptCB *cb);
void jf_small_close(JfSmall *s);      // the server stops converting
// How far a downloaded film was watched (seconds, -1: seen), told to the server unless it knows of further: the Brick's clock
// can be unset, so which is newest can't be known. 1 done with it (also when the server was further, or lost the film), 0 no answer.
int jf_tell_pos(const char *item_id, double pos, const struct AVIOInterruptCB *cb);
void jf_cover_url(const char *item_id, char *out, size_t n);   // a 2:3 cover to keep next to the file
