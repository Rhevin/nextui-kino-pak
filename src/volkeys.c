// The volume buttons, read next to NextUI. A file of its own: linux/input.h has BTN_ names that main.c uses too.
#include "kino.h"
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

// When a volume button was last pressed or let go (0: never), and whether one is down now. SDL doesn't tell; NextUI's
// keymon, which acts on them, reads the same devices.
Uint32 volume_buttons(int *down) {
  static int fds[16], n = -1; static Uint32 at;
  #define HAS(bits, k) ((bits)[(k) / 8] >> ((k) % 8) & 1)
  if (n < 0) {
    n = 0;
    for (int i = 0; i < 16; i++) {
      char path[32]; snprintf(path, sizeof path, "/dev/input/event%d", i);
      unsigned char can[KEY_MAX / 8 + 1] = { 0 };
      int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
      if (fd < 0) continue;
      if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof can), can) >= 0 && HAS(can, KEY_VOLUMEUP)) fds[n++] = fd; else close(fd);
    }
  }
  if (down) *down = 0;
  for (int i = 0; i < n; i++) {
    struct input_event e;
    while (read(fds[i], &e, sizeof e) == sizeof e)
      if (e.type == EV_KEY && (e.code == KEY_VOLUMEUP || e.code == KEY_VOLUMEDOWN)) at = SDL_GetTicks();
    unsigned char now[KEY_MAX / 8 + 1] = { 0 };
    if (down && ioctl(fds[i], EVIOCGKEY(sizeof now), now) >= 0) *down |= HAS(now, KEY_VOLUMEUP) || HAS(now, KEY_VOLUMEDOWN);
  }
  #undef HAS
  return at;
}
