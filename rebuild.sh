#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
BASE="$PWD"
case "${1:-app}" in
  app|workers) target="${1:-app}" ;;
  *) echo 'Usage: ./rebuild.sh [app|workers]' >&2; exit 2 ;;
esac
if ! command -v blood >/dev/null;then
  echo 'Blood 0.0.25 needs to be on your PATH.' >&2; exit 2
fi
if [[ ! -d /opt/homebrew/opt/ffmpeg/include/libavformat ]];then
  echo 'This build expects FFmpeg 8 at /opt/homebrew/opt/ffmpeg.' >&2; exit 2
fi
if [[ "$target" = app && ! -f "${PRH:-}/PrSDKExport.h" ]]; then
  echo 'Set PRH to the Premiere Pro SDK Examples/Headers folder, or run ./rebuild.sh workers for an SDK-free build.' >&2
  exit 2
fi
. ./script/build-cache.sh
mkdir -p Encoder/bin
(
  export BLOOD_DB="$BLOODEFFECTS_CACHE/revision.db"
  cd RevisionEngine
  ./build.sh test
  cp -c build/blood-revise ../Encoder/bin/blood-revise.next || cp build/blood-revise ../Encoder/bin/blood-revise.next
  mv -f ../Encoder/bin/blood-revise.next ../Encoder/bin/blood-revise
)
(
  export BLOOD_DB="$BLOODEFFECTS_CACHE/encoder.db"
  cd Encoder
  ./build.sh test
)
(
  export BLOOD_DB="$BLOODEFFECTS_CACHE/encoder.db.compare"
  cd Verifier
  ./build.sh test
  cp build/blood-compare ../Encoder/bin/blood-compare
)
if [[ "$target" = workers ]]; then
  echo "Built the encoder, revision tool and comparator in $BASE/Encoder/bin"
  exit 0
fi
if [[ -n "${AE_EX:-}" ]]; then
  ./Native/package.sh both
else
  ./Native/package.sh premiere
fi
BLOOD_DB="$BLOODEFFECTS_CACHE/encoder.db" ./Encoder/script/build_and_run.sh --package
echo "Your new app is in $BASE/Encoder/dist"
