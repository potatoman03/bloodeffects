#!/bin/bash
# Local, static 8-bit codec for the independent Blood command-line worker.
# The source and changes are included. No downloads or system installation.
set -euo pipefail
cd "$(dirname "$0")"
[[ "$(uname -m)" = arm64 ]] || { echo 'This profile requires Apple silicon.' >&2;exit 1; }
mkdir -p build/avc build/headers
(
 cd build/avc
 if [[ ! -f config.mak || ../../ThirdParty/x264/configure -nt config.mak || ../../build_avc.sh -nt config.mak ]];then
   ../../ThirdParty/x264/configure --enable-static --disable-cli --enable-pic --bit-depth=8 --chroma-format=420 --disable-interlaced --disable-opencl --extra-cflags='-O3 -mcpu=apple-m1'
 fi
 # Blood accepts regular build inputs. The upstream out-of-tree
 # configure script creates a link to the unmodified source Makefile.
 if [[ -L Makefile ]];then
   test "$(readlink Makefile)" = ../../ThirdParty/x264/Makefile
   unlink Makefile
 fi
 cp -f ../../ThirdParty/x264/Makefile Makefile
 make -j4 lib-static
)
cp -f ThirdParty/x264/x264.h build/avc/x264_config.h build/headers/
cp -f build/avc/libx264.a build/avc/libbloodavc.a
