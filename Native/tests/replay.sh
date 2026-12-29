#!/bin/bash
# Replay only the native plug-in and an SDK double. No applications opened.
# Use the mapped 76 Mbps file from the blood-encoder master command for source reuse.
# For a fresh test instead, set BLOOD_HOST_FRESH=1 and supply texture.mp4.
set -euo pipefail
src="${1:?Path of a prepared 10-minute 4K master}"
dest="${2:?New absolute folder for output and traces}"
[[ "$src" = /* && "$dest" = /* && -f "$src" && ! -e "$dest" ]] || exit 2
cd "$(dirname "$0")/.."
mkdir -p build
. ./Flags.sh
ulimit -c 0
"${CXX[@]}" -isystem "${PRH:?Set PRH to the Premiere SDK Headers folder}" tests/PremiereHost.mm -framework Foundation -o build/pr-host
mkdir "$dest"
df -k "$dest" | awk 'END { exit ($4<14000000) }' || { echo "Allow 14 GB of working space.";exit 2; }
python3 -B - "$src" "$dest/Frames.yuv" <<'PY'
import sys,subprocess
with open(sys.argv[2],'xb') as out:
    for shot in [1,0,3,2,4]:
        for f in [0,1800,3599]:
            n=shot*3600+f
            subprocess.run(['ffmpeg','-nostdin','-loglevel','error','-xerror','-threads','2','-ss',f'{n/30:.9f}','-i',sys.argv[1],
                '-an','-frames:v','1','-pix_fmt','yuv420p','-f','rawvideo','-threads','1','-'],stdout=out,check=True)
    assert out.tell()==3840*2160*3//2*15
PY
python3 -B ../Encoder/bench/measure.py "$dest/replay.csv" -- "$PWD/build/pr-host" "$PWD/dist/Blood Render H.264.bundle/Contents/MacOS/Blood Render H.264" "$dest" "$src"
if [[ -n "${BLOOD_HOST_FRESH:-}" ]]; then
  python3 -B ../Encoder/bench/audit.py "$dest/Fresh.mp4" --report "$dest/check.json" >"$dest/audit.log"
  python3 -B ../Encoder/bench/quality.py "$src" "$dest/Fresh.mp4" "$dest/quality.json" --source-order >"$dest/quality.log"
else
  python3 -B tests/check_replay.py "$src" "$dest/Reuse.mp4" > "$dest/check.json"
fi
cat "$dest/check.json"
