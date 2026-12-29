// Headphones in the socket (H700). NextUI doesn't look, and the kernel has no input device for it: only the pin itself,
// "gpio-259 ( |Headphone detection ) in  hi", in debugfs, which BaseOS mounts.
#include "kino.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef GPIO_FILE   // test/sound.sh has its own
#define GPIO_FILE "/sys/kernel/debug/gpio"
#endif

int jack_in(void) {   // 1: headphones; 0: none, or a device that doesn't say
  static Uint32 at; static int in = -1;
  Uint32 now = SDL_GetTicks();
  if (in >= 0 && now - at < 500) return in;
  at = now;
  char b[8192]; size_t n = 0; ssize_t r;
  int fd = open(GPIO_FILE, O_RDONLY | O_CLOEXEC), was = in;
  while (fd >= 0 && n < sizeof b - 1 && (r = read(fd, b + n, sizeof b - 1 - n)) > 0) n += r;
  if (fd >= 0) close(fd);
  b[n] = 0;
  char dir[4] = "", level[4] = "", *p = strstr(b, "Headphone detection");
  if (p) p = strchr(p, ')');
  in = p && sscanf(p, ") %3s %3s", dir, level) == 2 && !strcmp(level, "hi");
  if (in != was) fprintf(stderr, "headphones: %s\n", !p ? "no pin to read" : in ? "in" : "out");
  return in;
}
