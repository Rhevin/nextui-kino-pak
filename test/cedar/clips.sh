#!/bin/bash
# clips.sh SOURCE CLIPDIR BENCHDIR : test films, from any 1080p source of 4 minutes or more
SRC=$1 C=$2 B=$3; T="-ss ${START:-200}"
e() { local o=$1 d=$2 vf=$3 x=$4; shift 4; ffmpeg -nostdin -v error -y $T -t $d -i "$SRC" -map 0:v:0 -an -sn -map_metadata -1 -vf "$vf" -c:v libx265 -preset ${P:-veryfast} -x265-params "log-level=error:pools=4:$x" "$@" "$C/$o" || echo "FAILED $o"; }
b() { local o=$1 d=$2 vf=$3 r=$4; ffmpeg -nostdin -v error -y $T -t $d -i "$SRC" -map 0:v:0 -map 0:a:0 -sn -map_metadata -1 -vf "$vf" -c:v libx265 -preset fast -b:v $r -x265-params log-level=error:pools=4 -c:a aac -ac 2 "$B/$o" || echo "FAILED $o"; }
j() { while [ $(jobs -rp | wc -l) -ge 4 ]; do sleep .3; done; }
S480=scale=848:480:flags=area S720=scale=1280:720:flags=area
b h8-480.mkv 20 $S480,format=yuv420p 1200k & j; b h8-720.mkv 20 $S720,format=yuv420p 2500k & j; b h8-1080.mkv 65 format=yuv420p 5M & j
b h10-720.mkv 20 $S720,format=yuv420p10le 2500k & j; b h10-1080.mkv 20 format=yuv420p10le 5M & j
e main480.mkv 5 $S480,format=yuv420p crf=24 & j; e main720.mkv 5 $S720,format=yuv420p crf=24 & j; e main1080.mkv 5 format=yuv420p crf=24 & j
e ten480.mkv 5 $S480,format=yuv420p10le crf=24 & j; e ten720.mkv 5 $S720,format=yuv420p10le crf=24 & j; e ten1080.mkv 5 format=yuv420p10le crf=24 & j
P=medium e refs8.mkv 5 $S720,format=yuv420p ref=8:bframes=8:b-adapt=0 & j
P=medium e refs15.mkv 5 $S480,format=yuv420p ref=15:bframes=0:level-idc=62 & j
e opengop.mkv 20 $S720,format=yuv420p open-gop=1:keyint=48:min-keyint=48:scenecut=0 & j
e intra.mkv 4 $S720,format=yuv420p keyint=1 & j; e lowdelay.mkv 5 $S720,format=yuv420p bframes=0:rc-lookahead=5 & j
e longgop.mkv 25 $S480,format=yuv420p keyint=-1:scenecut=0 & j; e slices.mkv 5 $S720,format=yuv420p slices=4:wpp=1 & j
e ctu16.mkv 5 $S720,format=yuv420p ctu=16:max-tu-size=16 & j; P=slow e slow.mkv 5 $S720,format=yuv420p rect=1:amp=1:tskip=1:scaling-list=default:weightb=1 & j
e lossless.mkv 2 $S480,format=yuv420p lossless=1 & j; e vfr.mkv 5 "$S720,format=yuv420p,select='not(eq(mod(n\,5)\,3))'" crf=24 -fps_mode vfr & j
e fps60.mkv 5 "format=yuv420p,setpts=N/60/TB" crf=26 -r 60 & j; e high40m.mkv 5 "format=yuv420p,noise=alls=18:allf=t" bitrate=40000:vbv-maxrate=60000:vbv-bufsize=60000 & j
e uhd8.mkv 4 "scale=3840:2160,format=yuv420p" crf=26 & j; e uhd10.mkv 4 "scale=3840:2160,format=yuv420p10le" crf=26 & j
e odd854.mkv 4 "scale=854:480:flags=area,format=yuv420p" crf=24 & j; e odd1916.mkv 4 "scale=1916:1078:flags=area,format=yuv420p" crf=24 & j; e tiny.mkv 4 "scale=426:238:flags=area,format=yuv420p" crf=24 & j
e s422.mkv 3 $S720,format=yuv422p10le crf=24 & j; e s444.mkv 3 $S720,format=yuv444p crf=24 & j; e s12.mkv 3 $S720,format=yuv420p12le crf=24 & j
e pq10.mkv 3 $S720,format=yuv420p10le colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:hdr10=1 & j
e full.mkv 3 $S720:out_range=full,format=yuv420p range=full -color_range pc & j
e ra.ts 5 $S720,format=yuv420p crf=24 & j; e rb.ts 5 $S480,format=yuv420p crf=24 & j
for h in 480 1080; do ffmpeg -nostdin -v error -y $T -t 10 -i "$SRC" -map 0:v:0 -an -sn -map_metadata -1 -vf scale=-2:$h,format=yuv420p -c:v libx264 -preset veryfast -threads 4 "$C/h264-$h.mkv" & j; done
wait
ffmpeg -nostdin -v error -y -ss 6 -i "$C/opengop.mkv" -c copy -avoid_negative_ts disabled -copyts "$C/crastart.mkv"
cat "$C/ra.ts" "$C/rb.ts" > "$C/sizechange.ts"; rm "$C/rb.ts"; mv "$C/ra.ts" "$C/annexb.ts"
# Kino itself: two sound tracks and two subtitles
printf '1\n00:00:00,500 --> 00:01:00,000\nFirst subtitle track\nsecond line\n' > "$B/a.srt"; sed s/First/Second/ "$B/a.srt" > "$B/b.srt"
ffmpeg -nostdin -v error -y -i "$B/h10-1080.mkv" -i "$B/a.srt" -i "$B/b.srt" -map 0:v -map 0:a -map 0:a -map 1 -map 2 -c copy -c:s srt -metadata:s:a:0 language=jpn -metadata:s:a:1 language=eng -metadata:s:s:0 language=eng -metadata:s:s:1 language=nor "$B/tracks.mkv"; rm "$B"/?.srt
