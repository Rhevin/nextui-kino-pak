#!/bin/sh
# The speaker sounds (SOUND_AF in src/player.c): FFmpeg takes them, a quiet voice comes out louder, a loud one doesn't
# clip. And the setting is kept. Needs ffmpeg and SDL2's headers.
set -e
cd "$(dirname "$0")/.."
SDL=$(sdl2-config --prefix 2>/dev/null || echo /usr)/include; [ -d "$SDL/SDL2" ] || SDL=/opt/homebrew/include
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cat > "$T/head.c" <<'C'
#include "kino.h"
#include <stdio.h>
#include <string.h>
C
cat > "$T/main.c" <<'C'
int main(int c, char **v) {
  store_open(v[1]);
  if (c > 2) return printf("%d\n", settings.sound) < 0;
  for (int i = 1; i < NSOUND; i++) printf("%.*s\n", (int)strlen(SOUND_AF[i]) - 8, SOUND_AF[i] + 7);
  settings.sound = SOUND_ANIME; settings_save(); return 0;
}
C
sed -n '/^#define SPEAKER_EQ/,/^static int speaker/p' src/player.c | sed '$d' > "$T/af.c"
cat "$T/head.c" "$T/af.c" "$T/main.c" > "$T/t.c"
cc -Wall -Isrc -Iui/dot/src -I"$SDL" -I"$SDL/SDL2" -o "$T/t" "$T/t.c" src/store.c src/lang.c
"$T/t" "$T" > "$T/af"
[ "$("$T/t" "$T" again)" = 2 ] || { echo "the setting is lost"; exit 1; }
peak() { ffmpeg -nostdin -hide_banner -f lavfi -i "sine=f=1000:d=3:r=48000,volume=$1,aformat=fltp:channel_layouts=stereo" -af "$2,atrim=1,astats=measure_perchannel=none" -f null - 2>&1 | sed -n 's/.*Peak level dB: //p'; }
n=0
while read -r af; do
  n=$((n + 1)); q=$(peak 0.08 "$af"); l=$(peak 16 "$af")   # sine is at -18 dB: -40 and +6 dB
  echo "$n: -40 dB comes out at $q, +6 dB at $l"
  awk "BEGIN { exit !($q > -39 && $l < -0.9) }" || { echo "wrong"; exit 1; }
done < "$T/af"
[ $n = 2 ] || exit 1
cat > "$T/j.c" <<'C'
#include "kino.h"
int jack_in(void); Uint32 SDL_GetTicks(void) { return 0; }
int main(void) { return jack_in(); }
C
cc -Wall -DGPIO_FILE="\"$T/gpio\"" -Isrc -Iui/dot/src -I"$SDL" -I"$SDL/SDL2" -o "$T/j" "$T/j.c" src/jack.c
jack() { "$T/j" 2>/dev/null && r=0 || r=$?; [ $r = $1 ] || { echo "headphones: $r with $2"; exit 1; }; }
jack 0 "no file"
printf 'gpiochip0: GPIOs 0-31:\n gpio-259 (                    |Headphone detection ) in  hi\n gpio-260 (                    |usb_id_det          ) in  lo\n' > "$T/gpio"; jack 1 "the pin high"
printf ' gpio-259 (                    |Headphone detection ) in  lo\n gpio-260 (                    |usb_id_det          ) in  hi\n' > "$T/gpio"; jack 0 "the pin low"
echo "sound: ok"
