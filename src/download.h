// Jellyfin downloads: a queue on a thread of its own, one file at a time, into Videos/Downloads as ordinary films with
// their cover and subtitles next to them. The list is kept in <user>/downloads.txt. The plan is in docs/DOWNLOADS.md.
#pragma once
#include "jellyfin.h"
#include <stddef.h>
#include <stdint.h>

enum { DL_NONE, DL_WAIT, DL_RUN, DL_DONE, DL_FAILED, DL_GONE, DL_OWED };   // DL_GONE: asked to be deleted, the thread does it
// DL_OWED: its file is gone, but the server hasn't heard how far it was watched. Neither is a download for the rest of Kino
typedef struct {
  char id[40], series_id[40];
  char path[900], title[256];   // the finished film; while it's coming in: path + ".part"
  int state;
  int64_t size, done;           // bytes; done: here and (after a restart) known to be safely on the card
  char why[64];                 // DL_FAILED: what went wrong, for the screen
  int small;                    // made small by the server: it comes in pieces, and size is a guess until the end
  int piece, pieces, audio;     // small: how many are here, of how many; the sound track asked for
  int64_t most;                 // small: the largest it can get
} DlItem;

void dl_start(const char *user_dir, const char *videos_dir);
void dl_stop(void);                              // quitting: what's here so far is kept
void dl_hold(int on);                            // a film streams from Jellyfin: the Wi-Fi is its
int dl_get(const char *id, DlItem *out);         // DL_* (DL_NONE: not a download); out may be NULL
int dl_get_path(const char *path, DlItem *out);  // the same, by the finished file
int dl_add(const JfItem *it, const JfFile *f, int small);   // 1 queued
void dl_remove(const char *id);                  // stops it, and deletes its files
void dl_retry(const char *id);
int dl_left(int *pct);                           // how many waiting or coming in; pct: of the one coming in, -1 none
int dl_pending(int i, DlItem *out);              // the i-th that isn't done: coming in, then waiting, then failed; 0: no more
int dl_going(const char *path);                  // asked to be deleted, but the thread is busy with another film: not listed
int dl_coming(const char *dir);                  // how many of those go into this folder, or one in it
int dl_pct(const DlItem *d);
double dl_secs(const DlItem *d);                 // how long the rest takes, by the last speed measured (0: none yet)
double dl_rate(void);                            // bytes a second of the one coming in, 0: not measured yet
int64_t dl_free(void);                           // room on the card, less what the queue still needs; -1 unknown
int dl_fits(int64_t size, char *why, size_t n);  // 0: why not
unsigned dl_changes(void);                       // counts up when a file came or went: a folder on screen is listed again
const char *dl_folder(void);
void dl_positions(void);                         // after a film, and at the start: places in resume.txt the server hasn't heard of are sent
