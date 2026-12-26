#!/bin/sh
# Which file names count as episodes (a list and Up next) and which as films (covers): looks_episode() in src/main.c.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
{ printf '#include <%s>\n' ctype.h stdio.h string.h strings.h; sed -n '/^static int looks_episode/,/^}/p' src/main.c; cat <<'E'
int main(void) {
  const char *eps[] = { "A - S01E02.mkv", "1x02.mkv", "Episode 3.mkv", "Show - 02.mkv", "Show BD - 25 END.mkv", "[Grp] Show - 07 [1080p].mkv",
                        "Show - 07v2 [x].mkv", "Show - 101 (BD).mkv", "Show - 03 - Title.mkv", NULL };
  const char *films[] = { "Night Ferry.mp4", "Blade Runner - 2049.mkv", "Alien - 1979 (Cut).mkv", "Movie - 12 Monkeys.mkv", "Film - 2.mkv", "Show -", NULL };
  int bad = 0;
  for (int i = 0; eps[i]; i++) if (!looks_episode(eps[i])) bad = printf("not seen as an episode: %s\n", eps[i]);
  for (int i = 0; films[i]; i++) if (looks_episode(films[i])) bad = printf("not seen as a film: %s\n", films[i]);
  if (!bad) puts("names: ok");
  return !!bad;
}
E
} > "$T/names.c"
cc -Wall -fsanitize=address -o "$T/names" "$T/names.c"
"$T/names"
