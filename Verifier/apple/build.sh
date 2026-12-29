#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p ../build
swiftc -O -parse-as-library -D BLOOD_PLANES_SIMD -import-objc-header PlaneDelta.h ApplePlanes.swift -o ../build/apple-planes
