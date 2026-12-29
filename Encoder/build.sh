#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
command -v blood >/dev/null || { echo "Blood 0.0.25 required" >&2; exit 1; }
[[ -d /opt/homebrew/include/libavformat ]] || { echo 'Install FFmpeg 8 with Homebrew first' >&2; exit 1; }
mkdir -p bin build/headers
bash build_avc.sh
for lib in libavformat libavcodec libavutil libswresample; do
    [[ -d build/headers/$lib ]] || cp -cR "/opt/homebrew/opt/ffmpeg/include/$lib" build/headers/ || cp -R "/opt/homebrew/opt/ffmpeg/include/$lib" build/headers/
done
if [[ ${1:-} = test ]]; then
    blood test
    blood check
    blood lint
fi
blood build --release -o bin/blood-encoder
