#!/bin/sh
# The order of the last played films (src/store.c), also after saving and starting again. Needs SDL2's headers.
set -e
cd "$(dirname "$0")/.."
SDL=$(sdl2-config --prefix 2>/dev/null || echo /usr)/include; [ -d "$SDL/SDL2" ] || SDL=/opt/homebrew/include
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cat > "$T/t.c" <<'C'
#include "kino.h"
#include <stdio.h>
#include <string.h>
static int bad;
static void want(const char *what, const char *order) {
  char got[64] = ""; const char *p;
  for (int i = 0; (p = store_recent(i)); i++) strcat(got, p);
  if (strcmp(got, order)) bad = printf("%s: %s, not %s\n", what, got, order);
}
int main(int c, char **v) {
  (void)c; store_open(v[1]);
  if (settings.recent != 3) bad = printf("3 is the default\n");
  want("none", "");
  store_set_resume("a", 300, 1000); store_set_resume("b", 300, 1000); store_set_resume("c", -1, 0); store_set_resume("d", 300, 1000);
  want("new ones", "dcba");
  store_set_resume("b", 400, 1000); want("played again", "bdca");
  store_set_resume("b", 500, 1000); want("still playing", "bdca");
  store_set_resume("a", -1, 0);     want("played to the end", "abdc");
  store_set_resume("d", 5, 1000);   want("from the start, hardly begun", "abc");
  double pos; if (store_resume("b", &pos, NULL) != RES_PARTIAL || pos != 500) bad = printf("b's position is lost\n");
  store_save(); store_set_resume("c", 300, 1000); store_set_resume("x", 300, 1000); settings.recent = 7; settings_save();
  store_save(); return !!bad;
}
C
printf '#include "kino.h"\n#include <stdio.h>\n#include <string.h>\nint main(int c, char **v) { (void)c; store_open(v[1]); char g[64] = ""; const char *p; for (int i = 0; (p = store_recent(i)); i++) strcat(g, p);\n  if (strcmp(g, "xcab") || settings.recent != 7) return printf("after a restart: %%s, %%d\\n", g, settings.recent); return puts("recent: ok") < 0; }\n' > "$T/r.c"
for x in t r; do cc -Wall -fsanitize=address -Isrc -Iui/dot/src -I"$SDL" -I"$SDL/SDL2" -o "$T/$x" "$T/$x.c" src/store.c src/lang.c; done
"$T/t" "$T" && "$T/r" "$T"
