#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
. ./Flags.sh
mkdir -p build
headers="${AE_EX:?Set AE_EX to the After Effects SDK Examples folder}/Headers"
xcrun Rez -useDF -i "$headers" -i "$AE_EX/Resources" -d __arm64__=1 -d __MACH__=1 -d __APPLE__=1 AfterEffects/Module.r -o build/Module.rsrc
"${CXX[@]}" -isystem "$headers" -isystem "$headers/SP" -isystem "$AE_EX/Util" -c AfterEffects/Module.mm -o build/Module.o
