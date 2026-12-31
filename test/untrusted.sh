#!/bin/sh
# What comes from outside: keys cut out of the log without writing past its buffer (log_redacted() in src/player.c), and
# a server's picture sizes that make no sense (jf_trickplay_load() in src/jellyfin.c).
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
{ printf '#include <%s>\n' stdio.h string.h strings.h; sed -n '/^static void log_redacted/,/^}/p' src/player.c; cat <<'E'
int main(void) {
  static char b[4200];
  log_redacted("t", "Token=\"SECRET\", x"); log_redacted("t", "http://h/x?api_key=SECRET&a=1");
  for (int pad = 1990; pad < 2060; pad++) { memset(b, 'a', pad); strcpy(b + pad, "x-emby-token=\"SECRET\" end"); log_redacted("t", b); }
  return 0;
}
E
} > "$T/log.c"
{ printf '#include <%s>\n' stdio.h string.h; echo '#include "cJSON.h"
static char user_id[64]; static const char *answer;
static cJSON *http_json(const char *m, const char *p, const char *b, int *e) { (void)m; (void)p; (void)b; (void)e; return cJSON_Parse(answer); }'
sed -n '/^static double jnum/p; /^static struct { char item\[40\]/p; /^void jf_trickplay_load/,/^}/p' src/jellyfin.c; cat <<'E'
static int count(double w, double h, double cols, double rows, double ms) {
  static char a[400]; answer = a;
  snprintf(a, sizeof a, "{\"Items\":[{\"Trickplay\":{\"s\":{\"320\":{\"Width\":%f,\"Height\":%f,\"TileWidth\":%f,\"TileHeight\":%f,\"Interval\":%f,\"ThumbnailCount\":9}}}}]}", w, h, cols, rows, ms);
  jf_trickplay_load("i"); return tp.count;
}
int main(void) {
  int bad = count(320, 180, 10, 10, 10000) != 9 || count(-320, 180, 10, 10, 10000) || count(320, -180, 10, 10, 10000) ||
            count(1e9, 180, 10, 10, 10000) || count(320, 180, .5, 10, 10000) || count(320, 180, 10, 1e9, 10000) || count(320, 180, 10, 10, .5);
  if (bad) puts("a picture size from the server was taken wrongly");
  return bad;
}
E
} > "$T/tp.c"
cc -w -fsanitize=address -o "$T/log" "$T/log.c" && cc -w -fsanitize=address -Isrc/vendor -o "$T/tp" "$T/tp.c" src/vendor/cJSON.c -lm
"$T/log" 2> "$T/out" || { grep -a -m1 ERROR "$T/out"; exit 1; }
if grep -aq SECRET "$T/out"; then echo "a key is in the log"; exit 1; fi
"$T/tp"
echo "untrusted: ok"
