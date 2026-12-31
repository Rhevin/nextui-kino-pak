#!/bin/sh
# The year in a name, and which video stands for a folder: name_year() and first_in() in src/main.c.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
{ printf '#include <%s>\n' ctype.h dirent.h stdio.h stdlib.h string.h strings.h sys/stat.h
  sed -n '/^static int natcmp/,/^}/p;/^static int is_folder/,/^}/p;/^static int first_in/,/^}/p;/^static int name_year/,/^}/p' src/main.c > "$T/f.c"
  echo 'static int skipped(const char *n) { return n[0] == 46; }'
  echo 'static int is_video(const char *n) { return !!strstr(n, ".mkv"); }'
  cat "$T/f.c"; cat <<'C'
int main(int c, char **v) {
  static const struct { const char *in, *out; int year; } t[] = {
    { "Solo Leveling (2024)", "Solo Leveling", 2024 }, { "Dandadan (2024) [tmdbid-240411]", "Dandadan", 2024 },
    { "Show (TV) (2011)", "Show (TV)", 2011 }, { "Show (2012-2021)", "Show (2012-2021)", 0 }, { "Film (2012) (Digital)", "Film (2012) (Digital)", 0 },
    { "Show (20", "Show (20", 0 }, { " (2024)", " (2024)", 0 }, { "2012", "2012", 0 } };
  int bad = 0; char b[256]; (void)c;
  for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
    snprintf(b, sizeof b, "%s", t[i].in); int y = name_year(b);
    if (y != t[i].year || strcmp(b, t[i].out)) bad = printf("%s: %s, %d\n", t[i].in, b, y);
  }
  chdir(v[1]);
  if (first_in("empty", 0, b, sizeof b) || first_in("gone", 1, b, sizeof b)) bad = printf("something in nothing\n");
  if (!first_in("show", 1, b, sizeof b) || strcmp(b, "show/Season 01")) bad = printf("first season: %s\n", b);
  if (!first_in("show/Season 01", 0, b, sizeof b) || strcmp(b, "show/Season 01/E2.mkv")) bad = printf("first video: %s\n", b);
  if (!bad) puts("folders: ok");
  return !!bad;
}
C
} > "$T/t.c"
sed -i.bak '1i\
#include <unistd.h>
' "$T/t.c"
mkdir -p "$T/d/empty" "$T/d/show/extras" "$T/d/show/Season 01" "$T/d/show/Season 02"; touch "$T/d/show/Season 01/E10.mkv" "$T/d/show/Season 01/E2.mkv" "$T/d/show/Season 01/A.srt" "$T/d/show/poster.jpg"
cc -Wall -fsanitize=address -o "$T/t" "$T/t.c"
"$T/t" "$T/d"
