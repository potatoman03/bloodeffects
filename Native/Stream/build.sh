#!/bin/bash
set -eu
cd "$(dirname "$0")"
mkdir -p build
. ../../script/build-cache.sh
export BLOOD_DB="$BLOODEFFECTS_CACHE/stream.db"
blood check
blood lint
blood test
blood build bloodstream --emit staticlib --release --rt-prefix benc --emit-header build/BloodStream.h -o build/libBloodStream.a
