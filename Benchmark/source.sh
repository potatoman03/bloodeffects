#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")" || exit
dest="${1:?absolute path to new fixture.mp4}"
seconds="${2:-600}"
[[ "$dest" = /* && ! -e "$dest" && ! -L "$dest" ]] || exit 2
[[ "$seconds" =~ ^[1-9][0-9]{0,3}$ ]] && (( 10#$seconds <= 600 )) || exit 2
scratch="$(mktemp -d)"
trap 'rm -f "$scratch/pattern"; rmdir "$scratch"' EXIT
clang -O3 pattern.c -o "$scratch/pattern"
"$scratch/pattern" "$((seconds*30))" | ffmpeg -n -nostdin -hide_banner -v warning -stats -stats_period 10 \
 -f rawvideo -pix_fmt nv12 -s 3840x2160 -r 30 -i pipe:0 \
 -f lavfi -i "aevalsrc=0.08*sin(2*PI*440*t)*lt(mod(t\\,1)\\,0.06)|0.08*sin(2*PI*880*t)*lt(mod(t+0.5\\,1)\\,0.06):s=48000:d=$seconds" \
 -map 0:v -map 1:a -c:v h264_videotoolbox -profile:v high -allow_sw 0 -bf 0 -g 60 -b:v 24M \
 -color_primaries bt709 -colorspace bt709 -color_trc bt709 -color_range tv -c:a aac -b:a 192k -ar 48000 -ac 2 "$dest"
