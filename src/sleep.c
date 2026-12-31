// Putting the H700 handhelds to sleep. NextUI has no service for it: the menu and the games each do it themselves, so
// Kino has to as well, with the same steps as NextUI's PWR_sleep.
#include "kino.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SUPPLY "/sys/class/power_supply/"

static int rd(const char *path) {
  char b[16]; int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;
  ssize_t n = read(fd, b, sizeof b - 1);
  close(fd);
  if (n <= 0) return 0;
  b[n] = 0;
  return atoi(b);
}
static void wr(const char *path, int v) {
  int fd = open(path, O_WRONLY | O_CLOEXEC);
  if (fd < 0) return;
  if (dprintf(fd, "%d", v) < 0) fprintf(stderr, "sleep: can't write %s\n", path);
  close(fd);
}
static int backlight(unsigned long request, int v) {   // 0x102 sets the panel's brightness (0-255), 0x103 reads it
  int fd = open("/dev/disp", O_RDWR | O_CLOEXEC);
  if (fd < 0) return -1;
  unsigned long arg[4] = { 0, v, 0, 0 };
  int r = ioctl(fd, request, arg);
  close(fd);
  return r;
}

int sleep_hdmi(void) {   // plugged into a TV ("HDMI=1"): NextUI stays awake then too
  char b[32] = ""; FILE *f = fopen("/sys/class/extcon/hdmi/state", "re");
  if (f) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); }
  return strstr(b, "=1") != NULL || atoi(b) > 0;
}
int sleep_charging(void) { return rd(SUPPLY "axp2202-usb/online") == 1 && rd(SUPPLY "axp2202-battery/time_to_full_now") > 0; }

static void screen(int on) {
  static int was = -1;
  if (!on) {   // NextUI's helpers rest too: no volume or brightness keys in a pocket
    was = backlight(0x103, 0);
    if (was > 0) backlight(0x102, 0);
    wr("/sys/class/graphics/fb0/blank", 1);
    if (system("killall -STOP keymon.elf batmon.elf audiomon.elf 2>/dev/null") < 0) perror("sleep: killall");
  } else {
    if (system("killall -CONT keymon.elf batmon.elf audiomon.elf 2>/dev/null") < 0) perror("sleep: killall");
    wr("/sys/class/graphics/fb0/blank", 0);
    if (was > 0) backlight(0x102, was);
  }
  wr(SUPPLY "axp2202-battery/work_led", on);
}

void sleep_now(void) {   // NextUI's own script: comes back when the handheld wakes
  screen(0);
  fflush(NULL); sync();
  if (system("\"$SYSTEM_PATH/bin/suspend\" >/dev/null") != 0) fprintf(stderr, "sleep: suspend failed\n");
  screen(1);
}
