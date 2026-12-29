#!/bin/bash
# Calls a locally built AEIO binary in an SDK host double. Requires no running editor.
set -euo pipefail
cd "$(dirname "$0")/.."
. ./Flags.sh
headers="${AE_EX:?Set AE_EX to the After Effects SDK Examples folder}/Headers"
mkdir -p build
"${CXX[@]}" -isystem "$headers" -isystem "$headers/SP" -isystem "$AE_EX/Util" tests/AfterEffectsHost.mm -framework Foundation -o build/ae-host
dest=$(mktemp -d "$PWD/build/ae.XXXXXX")
trap 'rm -r "$dest"' EXIT
ulimit -c 0
build/ae-host "$PWD/dist/Blood Output.plugin/Contents/MacOS/Blood Output" "$dest"
PYTHONPATH=tests python3 -B - "$dest" <<'PY'
from verify import check,Fraction,root,json
tests=[check("AE Adobe Silent",640,360,12,30,0,0,1),check("AE Output 音",640,360,60,30,48000,2,1),
    check("AE Fractional",640,360,91,Fraction(30000,1001),44100,1,2),
    check("AE No Sound",640,360,10,25,0,0,1),
    check("AE Byte",640,360,48,24,48000,2,1),
    check("AE Rounded",640,360,91,Fraction(30000,1001),48000,2,1),
    check("AE Rounded Exact",640,360,71,Fraction(24000,1001),48000,2,1),
    check("AE Partial",640,360,72,Fraction(24000,1001),48000,2,1,audio_frames=71),
    check("AE UHD",3840,2160,12,30,48000,2,1)]
assert (root/'Existing.mp4').read_bytes()==b'Keep existing file'
import os
expected=12 if os.getenv('BLOOD_TEST_MEDIA_ENCODER') else 10
assert len(list(root.glob('*.mp4')))==expected,sorted(x.name for x in root.glob('*.mp4'))
assert not list(root.glob('.blood-export.*'))
print(json.dumps(dict(host='SDK callback simulation',tests=tests,cleanup=True,collision=True),indent=2))
PY

if [[ -n "${BLOOD_TEST_MEDIA_ENCODER:-}" ]]; then
    python3 -B tests/verify-aac.py "$dest" ae
fi
