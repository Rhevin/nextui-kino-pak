// The lid of the clamshells (RG SP, RG34XX SP). NextUI has no service that puts the device to sleep: the menu and the
// games each watch the lid themselves, so Kino has to as well. The same steps as NextUI's PWR_sleep, with its settings.
#include "kino.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SUPPLY "/sys/class/power_supply/"

static int rd(const char *path, int none) {
  char b[16]; int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return none;
  ssize_t n = read(fd, b, sizeof b - 1);
  close(fd);
  if (n <= 0) return none;
  b[n] = 0;
  return atoi(b);
}
static void wr(const char *path, int v) {
  int fd = open(path, O_WRONLY | O_CLOEXEC);
  if (fd < 0) return;
  if (dprintf(fd, "%d", v) < 0) fprintf(stderr, "lid: can't write %s\n", path);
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

int lid_shut(void) { return rd(SUPPLY "axp2202-battery/hallkey", 1) == 0; }   // devices without a lid: no such file, or 1

int lid_charging(void) { return rd(SUPPLY "axp2202-usb/online", 0) == 1 && rd(SUPPLY "axp2202-battery/time_to_full_now", 0) > 0; }

int lid_hdmi(void) {   // plugged into a TV ("HDMI=1"): NextUI stays awake then too
  char b[32] = ""; FILE *f = fopen("/sys/class/extcon/hdmi/state", "re");
  if (f) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); }
  return strstr(b, "=1") != NULL || atoi(b) > 0;
}

int lid_timeout(void) {   // NextUI's "Suspend timeout", in seconds; 0: never
  char p[600], l[128]; int v = 30;
  const char *d = getenv("SHARED_USERDATA_PATH");
  snprintf(p, sizeof p, "%s/minuisettings.txt", d ? d : ".");
  FILE *f = fopen(p, "r");
  while (f && fgets(l, sizeof l, f)) sscanf(l, "suspendTimeout=%d", &v);
  if (f) fclose(f);
  return v;
}

void lid_screen(int on) {
  static int was = -1;
  if (!on) {   // NextUI's helpers rest too: no volume or brightness keys in a pocket
    was = backlight(0x103, 0);
    if (was > 0) backlight(0x102, 0);
    wr("/sys/class/graphics/fb0/blank", 1);
    if (system("killall -STOP keymon.elf batmon.elf audiomon.elf 2>/dev/null") < 0) perror("lid: killall");
  } else {
    if (system("killall -CONT keymon.elf batmon.elf audiomon.elf 2>/dev/null") < 0) perror("lid: killall");
    wr("/sys/class/graphics/fb0/blank", 0);
    if (was > 0) backlight(0x102, was);
  }
  wr(SUPPLY "axp2202-battery/work_led", on);
}

int lid_suspend(void) {   // NextUI's own script: comes back when the lid has been opened. 0: it couldn't
  fflush(NULL); sync();
  return system("\"$SYSTEM_PATH/bin/suspend\" >/dev/null") == 0;
}
