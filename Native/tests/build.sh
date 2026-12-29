#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
. ./Flags.sh
"${CXX[@]}" -c Mac/Movie.mm -o build/Movie.o
"${CXX[@]}" tests/Writer.mm "${MEDIA[@]}" -o build/writer-test
