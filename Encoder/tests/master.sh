#!/bin/sh
# Independent 10-minute selective-render fixture. Keep the new file local.
set -eu
out=${1:?Supply the full path of a new MP4}
seconds=${2:-600}
test ! -e "$out"
ffmpeg -hide_banner -nostdin -loglevel warning -n \
  -f lavfi -i 'testsrc2=size=3840x2160:rate=30' \
  -f lavfi -i 'aevalsrc=0.10*sin(2*PI*503*t)*lt(mod(t\,1)\,0.08)|0.10*sin(2*PI*911*t)*between(mod(t\,1)\,0.5\,0.58):s=48000' \
  -t "$seconds" -filter_threads 3 -vf 'format=nv12,setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709' \
  -c:v h264_videotoolbox -profile:v high -realtime true -prio_speed true -allow_sw 0 -b:v 24M -g 60 -bf 0 \
  -colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv \
  -c:a aac -ar 48000 -ac 2 -b:a 192k -progress pipe:1 -nostats "$out"
