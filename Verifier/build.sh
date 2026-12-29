#!/bin/sh
set -eu
cd "$(dirname "$0")"
mkdir -p build
if [ ! -f build/headers/libavcodec/avcodec.h ]; then
  cp -cR /opt/homebrew/opt/ffmpeg/include build/headers || cp -R /opt/homebrew/opt/ffmpeg/include build/headers
fi
if [ "${1:-}" = test ]; then
  blood test
  blood check
  blood lint
fi
blood build --release -o build/blood-compare
