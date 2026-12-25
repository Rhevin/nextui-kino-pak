#!/bin/sh
# Kino's tests on the device: this file is KinoTest.pak/launch.sh. Takes about 15 minutes. Writes only results.txt here and /tmp.
# Beside it: hwtest, press.so, new/ and old/ (a Kino.pak each), clips/, bench/.
cd "$(dirname "$0")" || exit 1
D=$PWD; L=$D/results.txt; LIB=$LD_LIBRARY_PATH; F=/tmp/show2.fifo; N=0
C=/sys/devices/system/cpu/cpu0/cpufreq; GOV="$SYSTEM_PATH/bin/governor.sh"; WAS=$(cat $C/scaling_governor)
gov() { [ -f "$GOV" ] && sh "$GOV" "$1" >/dev/null 2>&1; }
back() { [ "$WAS" = performance ] && gov performance || gov auto; }
trap back EXIT; trap 'exit 1' INT TERM
heat() { for z in /sys/class/thermal/thermal_zone*; do echo "$(cat $z/type)=$(($(cat $z/temp) / 1000))"; done 2>/dev/null | tr '\n' ' '; }
ve() { awk '/cedar|-ve/{for(i=2;i<=NF&&$i~/^[0-9]+$/;i++)s+=$i} END{print s+0}' /proc/interrupts; }
gpu() { for f in $GPUF; do echo "$(basename $f)=$(head -c 60 $f 2>/dev/null | tr '\n' ' ')"; done | tr '\n' ' '; }
say() { [ -p $F ] && timeout 2 sh -c "echo \"TEXT:$1\" > $F"; }
out() { echo "$*" >> "$L"; }

{ echo "kino tests $(date) kernel $(uname -r) governor $WAS"; heat; echo; echo "## interrupts"; grep -iE 'cedar|-ve|gpu|mali|CPU0' /proc/interrupts
  echo "## gpu files"; find /sys/devices/platform /sys/class/devfreq /sys/class/misc/mali0 -maxdepth 5 2>/dev/null | grep -iE 'gpu|mali' | grep -iE 'util|load|freq|state|power_policy' | head -30
  echo "## power"; for b in /sys/class/power_supply/*; do echo "$b: $(ls $b | tr '\n' ' ')"; done; } > "$L" 2>&1
GPUF=$(find /sys/devices/platform /sys/class/devfreq -maxdepth 5 2>/dev/null | grep -iE 'gpu|mali' | grep -E '/(utili[sz]ation|cur_freq|load)$' | head -4)
sync; gov performance

# --- 1: the decoder by itself
show2.elf --mode=daemon --image=none --fontsize=22 --texty=50 --text="Kino tests: about 15 minutes" > /dev/null 2>&1 & S=$!; sleep 1
hw() { N=$((N + 1)); say "Test $N: $1 $(basename $2 | cut -d. -f1)"; out "### $*"; sync
  LD_LIBRARY_PATH="$D/new/cedar-h700:$LIB" timeout -s KILL 130 ./hwtest "$@" > /tmp/hw.out 2>&1; r=$?
  grep -a '^T' /tmp/hw.out | cut -c1-240 >> "$L"; [ $r = 0 ] || { out "exit $r"; tail -5 /tmp/hw.out | cut -c1-200 >> "$L"; }
  [ -n "$SHOWLIB" ] && grep -aE 'total fbm|nIcVeVersion' /tmp/hw.out | sort -u | cut -c1-170 >> "$L"; sync; }
SHOWLIB=1
for c in main480 ten480 main720 ten720 main1080 ten1080 refs8 refs15 h264-480; do hw check clips/$c.mkv; done
SHOWLIB=
for c in opengop crastart intra lowdelay longgop slices ctu16 slow lossless vfr fps60 high40m odd854 odd1916 tiny full pq10 s422 s444 s12; do hw check clips/$c.mkv; done
hw check clips/annexb.ts; hw check clips/sizechange.ts
hw seek clips/opengop.mkv 30; hw seek clips/h264-1080.mkv 15
hw reopen clips/ten720.mkv 40; hw switch clips/main1080.mkv clips/h264-480.mkv 40; hw busy clips/main720.mkv
for c in h8-480 h8-720 h8-1080 h10-720 h10-1080; do hw speed bench/$c.mkv; hw speed bench/$c.mkv sw; done
say QUIT; echo QUIT > $F 2>/dev/null & sleep 1; kill $S 2>/dev/null

# --- 2: Kino itself
th() { for t in /proc/$1/task/*; do echo "${t##*/} $(tr ' ' '_' < $t/comm) $(cut -d' ' -f1 $t/schedstat)"; done 2>/dev/null; }
run() { # new|old, clip, hw|sw, governor, seconds
  gov $4; out "### kino $* ($(cat $C/scaling_governor)) before: $(heat)"; sync; i0=$(ve)
  P=$LIB; [ $3 = hw ] && P="$D/$1/cedar-h700:$LIB"
  (cd "$D/$1" && export LD_LIBRARY_PATH="$P" && exec timeout -s KILL $(($5 + 25)) ./kino --bench "$D/bench/$2" $5) > /tmp/kt.out 2>&1 & p=$!
  sleep 4; k=$(grep -lx kino /proc/[0-9]*/comm 2>/dev/null | head -1 | cut -d/ -f3); w=$(($5 - 5)); th $k > /tmp/a; : > /tmp/s; i=0
  while [ $i -lt $w ]; do echo "$(cat $C/scaling_cur_freq) $(awk '/MemAvailable/{print $2}' /proc/meminfo)" >> /tmp/s; [ $((i % 5)) = 2 ] && G=$(gpu); sleep 1; i=$((i + 1)); done
  th $k > /tmp/b; M=$(awk '/VmHWM/{print int($2/1024)}' /proc/$k/status 2>/dev/null); wait $p; r=$?
  awk -v w=$w 'NR==FNR{a[$1]=$3;next} {d=($3-a[$1])/w/1e7; s+=d; if (d>=.2) printf "  %s %.1f%%,", $2, d} END{printf " all %.1f%%\n", s}' /tmp/a /tmp/b >> "$L"
  awk '{f+=$1; if(!m||$2<m)m=$2} END{printf "  clock %.0f MHz, least free memory %d MB", f/NR/1000, m/1024}' /tmp/s >> "$L"
  out ", most memory of its own $M MB, engine interrupts $(($(ve) - i0)), gpu: $G, after: $(heat)"
  { grep -aE 'gave up|not available|picture:|doesn.t take|^bench' /tmp/kt.out | cut -c1-200 | sort -u; echo "exit $r"; } >> "$L"; sync; }
for c in h8-480 h8-720 h8-1080 h10-720 h10-1080; do run new $c.mkv hw performance 12; run new $c.mkv sw performance 12; done
for c in h8-720 h10-1080; do run old $c.mkv hw performance 12; run new $c.mkv hw performance 12; done
for c in h8-480 h8-720 h8-1080 h10-1080; do run new $c.mkv hw auto 14; done
sleep 20; run new h8-1080.mkv hw auto 60; sleep 40; run new h8-1080.mkv sw auto 60

# --- 3: Kino's buttons: jumps, pauses, tracks, one film after another. Then what is still held in the menu.
gov auto; mkdir -p /tmp/kt/sd/Videos; ln -sf $D/bench/tracks.mkv /tmp/kt/sd/Videos/A.mkv; ln -sf $D/bench/h8-720.mkv /tmp/kt/sd/Videos/B.mkv; ln -sf $D/clips/h264-1080.mkv /tmp/kt/sd/Videos/C.mkv
ui() { # new|old, name, buttons
  out "### buttons $1 $2"; sync; rm -rf /tmp/kt/user; mkdir -p /tmp/kt/user; echo intro=1 > /tmp/kt/user/settings.txt
  (cd "$D/$1" && export LD_LIBRARY_PATH="$D/$1/cedar-h700:$LIB" SDCARD_PATH=/tmp/kt/sd PRESS="$3" && exec timeout -s KILL 70 env LD_PRELOAD="$D/press.so" ./kino /tmp/kt/user "$D/$1") > /tmp/kt.out 2>&1; r=$?
  { grep -aE '^PRESS|gave up|not available|picture:|doesn.t take|end of file|egmentation|abort' /tmp/kt.out | cut -c1-160 | uniq -c; echo "exit $r"; } >> "$L"; sync; }
for b in old new; do ui $b films "3:f 3.5:12 4:1 9:f 10:0 13:f 13.5:12 14:1 19:0 22:f 22.5:12 23:1 28:0 31:f 32:q"; done
ui new jumps "3:12 4:1 7:14 7.3:14 8:13 8.2:13 8.4:13 9:14 9.2:13 9.4:14 9.6:13 11:1 11.5:1 12:1 12.5:1 13:1 13.5:1 17:0 20:f 21:q"
ui new tracks "3:12 4:1 7:11 8:12 9.5:12 11:14 12:12 13.5:12 15:11 16:1 19:0 22:f 23:q"

# --- 4: last, as these could upset the engine: 4K and broken files, then an ordinary film again
show2.elf --mode=daemon --image=none --fontsize=22 --texty=50 --text="Almost done" > /dev/null 2>&1 & S=$!; sleep 1; gov performance
hw check clips/uhd8.mkv; hw check clips/uhd10.mkv; for s in 1 2 3; do hw damage clips/longgop.mkv $s; done; hw damage clips/ten720.mkv 4; hw check clips/main720.mkv
{ echo "### kernel"; dmesg 2>/dev/null | grep -iE 'cedar|VE:|iommu|mali|oom' | tail -20; echo "### done $(date)"; } >> "$L"; sync
say "Done. Put the card in the Mac."; sleep 8; say QUIT; echo QUIT > $F 2>/dev/null & sleep 1; kill $S 2>/dev/null
exit 0
