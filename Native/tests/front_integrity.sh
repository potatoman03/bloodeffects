#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
. ./Flags.sh
out="$(mktemp -d "$PWD/build/reserve.XXXXXX")"
trap 'rm -rf "$out"' EXIT
python3 -B - "$out" <<'PY'
from pathlib import Path as P
import sys
out=P(sys.argv[1])
# Stop a disposable build of the writer before its final layout step.
mov=P('Mac/Movie.mm').read_text()
marker='if(!index::complete(impl->file,impl->reservation,!impl->copying))'
assert mov.count(marker)==1
(out/'Before.mm').write_text(mov.replace(marker,'if(false)'))
test=P('tests/Writer.mm').read_text()
test=test[:test.index('int main')].replace('Movie movie;','Movie movie; movie.reserveForHost(14406);')
test+='''
int main(int argc,char**argv){
    if(argc!=3 || exists(argv[1]))return 2;
    int n=atoi(argv[2]);
    render(argv[1],1280,720,90,30,1,n?48000:0,n,Layout::BGRA,PCM::PlanarFloat,1);
}
'''
(out/'Writer.mm').write_text(test)
PY
"${CXX[@]}" -c "$out/Before.mm" -o "$out/Before.o"
MEDIA[0]="$out/Before.o"
"${CXX[@]}" "$out/Writer.mm" "${MEDIA[@]}" -o "$out/generator"
"${CXX[@]}" tests/FrontVerify.mm "${MEDIA[@]}" -o "$out/check"
python3 -B tests/front_check.py "$out"
