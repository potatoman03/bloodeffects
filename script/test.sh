#!/bin/bash
# Test built artifacts with synthetic media. Leave real Adobe sessions alone.
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-app}" in
  app|workers) target="${1:-app}" ;;
  *) echo 'Usage: ./script/test.sh [app|workers]' >&2; exit 2 ;;
esac
unset BLOOD_TEST_MEDIA_ENCODER
python3 -B Verifier/tests/check.py
python3 -B Benchmark/check_gate.py
python3 -B Encoder/tests/match.py
python3 -B Encoder/tests/premiere_session.py
python3 -B Encoder/tests/premiere_mix.py
python3 -B Encoder/tests/premiere_chain.py
node Encoder/tests/premiere.js
node Encoder/tests/marked.js
node Encoder/tests/native_commands.js
if [[ "$target" = app ]]; then
  Encoder/tests/check_desktop.sh
  Encoder/tests/check_exits.sh
  Native/tests/premiere.sh
  if [[ -n "${AE_EX:-}" ]]; then Native/tests/ae.sh; fi
fi
echo "Passed $target tests."
