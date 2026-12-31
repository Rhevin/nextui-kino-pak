// Preloaded: the lid and the charger are files in $HOME (hallkey: 0 shut; online, time_to_full_now), for sleep.sh.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *m(const char *p, char *b) { const char *h = strstr(p, "axp2202"); if (!h || !getenv("HOME")) return p; sprintf(b, "%s/%s", getenv("HOME"), strrchr(p, '/') + 1); return b; }
int open(const char *p, int f, ...) { char b[600]; va_list v; va_start(v, f); int md = va_arg(v, int); va_end(v);
  static int (*r)(const char *, int, ...); if (!r) *(void **)&r = dlsym(RTLD_NEXT, "open"); return r(m(p, b), f, md); }
int open64(const char *p, int f, ...) { va_list v; va_start(v, f); int md = va_arg(v, int); va_end(v); return open(p, f, md); }
int __open_2(const char *p, int f) { return open(p, f, 0); }
int __open64_2(const char *p, int f) { return open(p, f, 0); }
