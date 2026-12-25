// Presses Kino's buttons on the device (LD_PRELOAD). PRESS="2:12 3:1 9.5:f 10:q": at 2 s button 12, at 9.5 s what is open and
// free, at 10 s quit as by the app itself.
#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static void facts(double at) {
  int n = 0, bufs = 0; char p[300], l[300]; DIR *d = opendir("/proc/self/fd"); struct dirent *e;
  while (d && (e = readdir(d))) { snprintf(p, sizeof p, "/proc/self/fd/%s", e->d_name); ssize_t k = readlink(p, l, sizeof l - 1); if (k > 0) { l[k] = 0; n++; if (strstr(l, "dmabuf") || strstr(l, "memfd:pic")) bufs++; } }
  if (d) closedir(d);
  long m = 0; FILE *f = fopen("/proc/meminfo", "r"); while (f && fgets(l, sizeof l, f)) if (sscanf(l, "MemAvailable: %ld", &m) == 1) break;
  if (f) fclose(f);
  fprintf(stderr, "\nPRESS at %.1f s: %d files open, %d of them picture memory, %ld MB free\n", at, n, bufs, m / 1024);
}
static void *press(void *u) { (void)u; char b[600]; snprintf(b, sizeof b, "%s", getenv("PRESS")); double t = 0; char *sv;
  for (char *p = strtok_r(b, " ", &sv); p; p = strtok_r(NULL, " ", &sv)) {
    char *c = strchr(p, ':'); if (!c) break;
    double at = atof(p); c++; if (at > t) usleep((at - t) * 1e6); t = at;
    SDL_Event e; memset(&e, 0, sizeof e);
    if (*c == 'f') { facts(at); continue; }
    if (*c == 'q') { e.type = SDL_QUIT; SDL_PushEvent(&e); break; }
    e.type = SDL_CONTROLLERBUTTONDOWN; e.cbutton.button = atoi(c); e.cbutton.state = 1; SDL_PushEvent(&e); usleep(50000); t += .05;
    e.type = SDL_CONTROLLERBUTTONUP; e.cbutton.state = 0; SDL_PushEvent(&e);
  }
  return NULL; }
__attribute__((constructor)) static void go(void) { if (getenv("PRESS")) { pthread_t t; pthread_create(&t, NULL, press, NULL); } }
