// Preloaded: Kino sees a Wi-Fi link, for the pretended Jellyfin server on this computer.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <net/if.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
FILE *fopen(const char *p, const char *m) {
  static FILE *(*real)(const char *, const char *); if (!real) *(void **)&real = dlsym(RTLD_NEXT, "fopen");
  if (strstr(p, "wlan0/operstate")) { FILE *f = tmpfile(); fputs("up\n", f); rewind(f); return f; }
  return real(p, m); }
FILE *fopen64(const char *p, const char *m) { return fopen(p, m); }
int ioctl(int fd, unsigned long rq, ...) {
  static int (*real)(int, unsigned long, void *); if (!real) *(void **)&real = dlsym(RTLD_NEXT, "ioctl");
  va_list v; va_start(v, rq); void *a = va_arg(v, void *); va_end(v);
  if (rq == SIOCGIFADDR && !strcmp(((struct ifreq *)a)->ifr_name, "wlan0")) return 0;
  return real(fd, rq, a); }
