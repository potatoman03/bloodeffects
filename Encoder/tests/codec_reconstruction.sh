#!/bin/bash
# Rebuild first with bash build_avc.sh. Do not modify the signed copies.
set -euo pipefail
cd "$(dirname "$0")/.."
base="$PWD"
unset CHECK_NV12_VIEW
folder="$(mktemp -d)"
trap 'rm -rf "$folder"' EXIT
if [[ ! -f build/avc/libbloodavc.a ]];then
    echo 'Run bash build_avc.sh before this test.' >&2
    exit 1
fi
clang -std=c11 -O3 -Wall -Wextra -Werror -IThirdParty/x264/common tests/levels.c -o "$folder/levels"
"$folder/levels"
clang -Wall -Wextra -O2 -I build/headers tests/codec_check.c build/avc/libbloodavc.a -lz -o "$folder/codec-check"
if [[ -n "${1:-}" ]];then
    fixture="$1"
    [[ "$fixture" = /* && -f "$fixture" ]] || exit 2
else
    fixture="$folder/numbered.mp4"
    bash "$base/tests/master.sh" "$fixture" 8
fi
cd "$folder"
trial() {
 local label="$1" w="$2" h="$3" frames="$4" rate="$5" workers="$6"
 shift 6
 ffmpeg -nostdin -v error -threads 4 "$@" -an -frames:v "$frames" -pix_fmt nv12 -f rawvideo - |
 "$folder/codec-check" "$w" "$h" "$frames" "$rate" "$workers" "$label.264" >"$label.out" 2>"$label.log"
 ffmpeg -nostdin -xerror -v error -threads 4 -f h264 -i "$label.264" -pix_fmt nv12 -f rawvideo - |
 "$folder/codec-check" "$w" "$h" "$frames" >"$label.decoder"
 if ! cmp "$label.out" "$label.decoder"; then
   diff -u "$label.out" "$label.decoder" | head -10
   exit 1
 fi
 grep 'kb/s' "$label.log" |tail -1|cut -c1-94
 echo "$label matched the independent decoder on all $frames frames"
 rm "$label.264"
}
trial tiny 384 216 147 1 1 -f lavfi -i "testsrc2=s=384x216:r=30"
trial odd 818 464 149 2 3 -f lavfi -i "testsrc2=s=818x464:r=30,scroll=h=0.003:v=0.004"
trial edge 956 534 98 2 2 -f lavfi -i "smptebars=s=956x534:r=30,scroll=h=0.008"
trial dense 1280 720 73 15 4 -f lavfi -i "testsrc2=s=1280x720:r=30,noise=c0s=17:c0f=t+u"
trial low 3840 2160 194 15 4 -ss 0 -i "$fixture"
trial high 3840 2160 135 76 8 -ss 1 -i "$fixture"
# Use a single lane to make the rate controller deterministic. The
# oracle reverses each row and UV pair in scalar C before the encoder.
unset CHECK_NV12_VIEW
for mode in oracle direct; do
 CHECK_NV12_VIEW="$mode" trial "$mode" 1280 720 147 12 1 -f lavfi -i "testsrc2=s=1280x720:r=30,scroll=h=0.005:v=0.004"
done
cmp oracle.out direct.out
echo "Direct NV12 rendering matched the scalar reference on all 147 pictures, including chroma."
