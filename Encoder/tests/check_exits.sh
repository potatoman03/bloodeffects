#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
mkdir -p build
dir="$(mktemp -d "$PWD/build/exit.XXXXXX")"
trap 'rm -r "$dir"' EXIT
swiftc -O -swift-version 5 Sources/BloodDesk/Services/WorkerExit.swift tests/WorkerExitChecks.swift -o "$dir/exits"
python3 -B -c 'import sys, subprocess;subprocess.run([sys.argv[1]],timeout=45,check=True)' "$dir/exits"
