#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
. ./Flags.sh
mkdir -p build
"${CXX[@]}" -isystem "${PRH:?Point PRH to the Premiere Pro C++ SDK Headers directory}" -c Premiere/Export.mm -o build/Export.o
"${CXX[@]}" -c Mac/Compressed.mm -o build/Compressed.o
"${CXX[@]}" -c Mac/Fresh.mm -o build/Fresh.o
