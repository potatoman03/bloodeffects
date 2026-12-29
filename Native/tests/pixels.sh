#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
. ./Flags.sh
mkdir -p build
"${CXX[@]}" -ffp-contract=off tests/HostPixels.mm -framework Foundation -framework Accelerate -o build/host-pixels
build/host-pixels
