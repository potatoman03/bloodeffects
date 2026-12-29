#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
dir="$(mktemp -d "$PWD/build/desktop.XXXXXX")"
trap 'rm -r "$dir"' EXIT
master="$dir/Audio & picture '音'.mp4"
project="$dir/Example.prproj"
src=Sources/BloodDesk
swiftc -swift-version 5 -O -o "$dir/SwiftChecks" "$src"/Models/*.swift "$src"/Services/*.swift tests/SwiftChecks.swift
if [[ $# -gt 0 ]];then
    cp -c "$1" "$master" || cp "$1" "$master"
else
    bash tests/master.sh "$master" 8 >/dev/null
fi
python3 -B tests/project_adapter.py "$master" --write-fixture "$project"
"$dir/SwiftChecks" "$PWD/dist/Blood Encoder.app/Contents/Resources/Tools" "$master" "$project" "$dir"
