#!/bin/bash
# Kino against a pretended video engine and GPU, on the computer. No picture is really decoded: this is about what is
# let go of when, and what happens when something fails. sim.sh PAK CLIPS, inside a container with gcc, Xvfb, SDL2 and
# Mesa; this folder on /t. PAK: a folder with kino, fonts and mpv; CLIPS: with tracks.mkv, h8-720.mkv, h8-480.mkv.
PAK=$1 C=$2; OUT=${OUT:-/tmp/out}; mkdir -p $OUT /tmp/lib; rm -f $OUT/*.txt $OUT/*.log; cd /tmp/lib
for l in libawh264 libawh265 libcdc_base libVE libvideoengine libMemAdapter liblogwrapper libcwrapper; do echo | gcc -shared -x c - -o $l.so; done
gcc -O2 -w -shared -fPIC /t/fake.c -o libvdecoder.so -lpthread && gcc -O2 -w -shared -fPIC /t/gl.c -o gl.so -ldl -lpthread && gcc -O2 -w -shared -fPIC /t/wifi.c -o wifi.so -ldl || exit 1
touch /dev/cedar_dev /dev/ion
export SDL_VIDEODRIVER=x11 SDL_VIDEO_X11_FORCE_EGL=1 SDL_RENDER_DRIVER=opengles2 SDL_AUDIODRIVER=dummy LIBGL_ALWAYS_SOFTWARE=1 PLATFORM=h700 KINO_MPV_LOG=all=warn DIRTY=1
D=20
one() { # name, buttons, settings... : the app itself
  local n=$1 p=${2//SHOT/$1}; shift 2; D=$((D+1))
  ( export "$@" DISPLAY=:$D OUT HOME=/tmp/$n SDCARD_PATH=/tmp/$n/sd; mkdir -p /tmp/$n/user /tmp/$n/sd/Videos; echo intro=1 > /tmp/$n/user/settings.txt; printf 'server=127.0.0.1\nuser_id=u\ntoken=t\ndevice_id=d\n' > /tmp/$n/user/jellyfin.txt; cp -r $PAK /tmp/$n/pak
    cp $C/tracks.mkv /tmp/$n/sd/Videos/A.mkv; cp $C/h8-720.mkv /tmp/$n/sd/Videos/B.mkv; cp $C/h8-480.mkv /tmp/$n/sd/Videos/C.mkv
    Xvfb :$D -screen 0 720x480x24 >/dev/null 2>&1 & X=$!; sleep 1.5; cd /tmp/$n/pak
    LD_LIBRARY_PATH=/tmp/lib PRESS="$p" timeout -s KILL 90 env LD_PRELOAD="/tmp/lib/gl.so $WIFI" ./kino /tmp/$n/user . > $OUT/$n.log 2>&1; echo "exit $?" >> $OUT/$n.log; kill $X
    { echo "== $n"; grep -aE '^SIM( BUG|: |  *end)|^SIM end|gave up|not available|end of file|copied|straight from|^exit' $OUT/$n.log | grep -avE 'layouts|stride' | uniq -c | cut -c1-150 | head -${LINES_MAX:-14}; } > $OUT/$n.txt ) &
}
# buttons: 0 back, 1 choose/pause, 11 up 12 down 13 left 14 right, 9 10 filter, 2 options
[ -n "$ONLY" ] && { python3 /t/jellyfin.py $C/h8-480.mkv > $OUT/server.txt & JF=$!; eval "$ONLY"; sleep ${ONLYS:-60}; kill $JF; wait; cat $OUT/*.txt; exit; }
one plain     "1.5:12 2:1 3:s=SHOT 8:0 12:q"
one jumps     "1.5:12 2:1 5:14 5.3:14 5.6:14 6:13 6.3:13 7:14 7.2:13 7.4:14 7.6:13 9:s=SHOT 10:0 13:q"
one pauses    "1.5:12 2:1 4:1 4.5:1 5:1 5.5:1 6:1 6.5:1 7:1 7.5:1 9:0 12:q"
one tracks    "1.5:12 2:1 4:11 4.5:12 5.5:12 6.5:14 7:12 8:12 9:11 10:1 11:s=SHOT 12:0 15:q"
one reopen    "1.5:12 2:1 4:0 5:1 7:0 8:1 10:0 11:1 13:0 14:1 16:0 17:1 19:0 22:q"
one films     "1.5:12 2:1 4:0 4.5:12 5:1 7:0 7.5:12 8:1 10:0 10.5:11 11:1 13:0 15:q"
one filter    "1.5:12 2:1 5:10 7:10 9:10 11:10 13:10 15:s=SHOT 16:0 18:q"
one noinit    "1.5:12 2:1 6:s=SHOT 8:0 10:q" NOINIT=1
one failing   "1.5:12 2:1 8:s=SHOT 10:0 12:q" FAILAT=60
one stalling  "1.5:12 2:1 12:s=SHOT 14:0 16:q" STALLAT=60
one noimage   "1.5:12 2:1 6:s=SHOT 8:0 10:q" NOIMAGE=1
one noimage5  "1.5:12 2:1 6:s=SHOT 8:0 10:q" NOIMAGE=5
one notexture "1.5:12 2:1 6:s=SHOT 8:0 10:q" NOTEX=3
python3 /t/jellyfin.py $C/h8-480.mkv > $OUT/server.txt & JF=$!
one credits   "4:1 6:1 8:1 13:3 15:s=SHOT 16:0 45:q" WIFI=/tmp/lib/wifi.so   # X at the credits, then back: the film must not play on ("end of file" here is the bug)
one subs      "4:1 6:1 8:1 11:0 13:12 14:1 18:s=SHOT 19:0 21:q" WIFI=/tmp/lib/wifi.so
while [ ! -f $OUT/credits.txt ]; do sleep 1; done; kill $JF; wait; cat $OUT/*.txt
