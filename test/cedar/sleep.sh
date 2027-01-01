#!/bin/bash
# Sleeping, waking and what comes after, with a pretended lid and suspend: sleep.sh PAK, in the container of sim.sh with
# this folder on /t, and red.mkv and blue.mkv (55 s of one colour, with sound) on /clip. Takes two minutes.
PAK=$1; OUT=/tmp/out; export OUT; mkdir -p $OUT /tmp/lib; cd /tmp/lib
gcc -O2 -w -shared -fPIC /t/gl.c -o gl.so -ldl -lpthread && gcc -O2 -w -shared -fPIC /t/sys.c -o sys.so -ldl || exit 1
export SDL_VIDEODRIVER=x11 SDL_VIDEO_X11_FORCE_EGL=1 SDL_RENDER_DRIVER=opengles2 SDL_AUDIODRIVER=dummy LIBGL_ALWAYS_SOFTWARE=1 PLATFORM=h700 DOT_SCREEN=720x480
one() { # name, Sleep when idle, what happens to the device, buttons
  export DISPLAY=:$1 HOME=/tmp/$2; shift; local n=$1 V=$HOME/sd/Videos/Show
  export SDCARD_PATH=$HOME/sd SYSTEM_PATH=$HOME/sys SHARED_USERDATA_PATH=$HOME
  mkdir -p $HOME/user $HOME/sys/bin $V; printf "intro=1\npausesleep=$2\n" > $HOME/user/settings.txt
  echo suspendTimeout=2 > $HOME/minuisettings.txt; echo 1 > $HOME/hallkey; echo 0 > $HOME/online; touch $HOME/slept
  printf '#!/bin/sh\necho slept >> $HOME/slept\nsleep 2\n' > $HOME/sys/bin/suspend; chmod +x $HOME/sys/bin/suspend
  ln -s /clip/red.mkv "$V/Show S01E01.mkv"; ln -s /clip/blue.mkv "$V/Show S01E02.mkv"; cp -r $PAK $HOME/pak; cd $HOME/pak
  Xvfb $DISPLAY -screen 0 720x480x24 >/dev/null 2>&1 & X=$!; sleep 1.5; (eval "$3") &
  PRESS=$4 timeout -s KILL 120 env LD_PRELOAD="/tmp/lib/gl.so /tmp/lib/sys.so" ./kino $HOME/user . > $OUT/$n.log 2>&1; kill $X
}
one 21 end    0 "" "2:12 3:1 4:1 80:0 82:q" &                       # to its end with the controls hidden: the next one plays
one 22 lid    0 'sleep 8; echo 0 > $HOME/hallkey; sleep 7; echo 1 > $HOME/hallkey' "2:12 3:1 4:1 22:1 97:0 99:q" &
one 23 paused 1 "" "2:12 3:1 4:1 10:1 50:1 60:0 62:q" &             # sleeps after 30 s, then plays on for 10 s
one 24 never  0 "" "2:12 3:1 4:1 10:1 60:q" &
one 25 power  1 'echo 1 > $HOME/online; echo 9 > $HOME/time_to_full_now' "2:12 3:1 4:1 10:1 60:q" &
one 26 quick  0 "" "2:12 3:1 4:1 10:0 10.05:1 20:0 22:q" &          # stopped and opened again at once: still playing
one 27 menu   1 "" "2:12 3:1 50:q" &                                # the list left alone: sleeps too
one 28 back   1 "" "2:12 3:1 3.6:12 4.2:1 78:q" &                   # the last one plays to its end: the list only just came up
one 29 behind 1 "" "2:12 3:1 4:1 8:2 50:q" &                        # Options over a film: it is paused meanwhile
wait $(jobs -p)
bad=0; no() { echo "$1"; bad=1; }
at() { awk -F'\t' '/S01E01/{print int($1)}' /tmp/$1/user/resume.txt; }
for n in end lid; do [ "$(at $n)" = -1 ] && grep -q 'S01E02' /tmp/$n/user/resume.txt || no "$n: didn't go on to the next episode"; done
[ -s /tmp/lid/slept ] || no "lid: didn't sleep"
[ "$(wc -l < /tmp/paused/slept)" = 1 ] || no "paused: slept $(wc -l < /tmp/paused/slept) times, not once"
[ "$(at paused)" -ge 12 ] || no "paused: the place after waking wasn't kept ($(at paused) s)"
[ -s /tmp/never/slept ] && no "never: slept"; [ -s /tmp/power/slept ] && no "power: slept while charging"
[ "$(wc -l < /tmp/menu/slept)" = 1 ] || no "menu: slept $(wc -l < /tmp/menu/slept) times, not once"
grep -aq 'end of file: reason 0' $OUT/back.log || no "back: the film didn't end"
[ -s /tmp/back/slept ] && no "back: slept as soon as the film ended"
[ "$(wc -l < /tmp/behind/slept)" = 1 ] || no "behind: slept $(wc -l < /tmp/behind/slept) times, not once"
[ "$(at quick)" -ge 12 ] || no "quick: stopped again by itself ($(at quick) s)"
[ $bad = 0 ] && echo "sleep: ok"; exit $bad
