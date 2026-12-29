#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${RUNNER_TEMP:-build}/passthrough-tests
mkdir -p "$out"
clang++ -std=c++20 -fPIC -shared tests/Passthrough/companion.cpp -o "$out/libtransparency.so"
clang++ -std=c++20 -Iinclude -Ishared -Isrc tests/Passthrough/policy.cpp \
  src/Passthrough/SeeThroughState.cpp -ldl -o "$out/test-policy"
LD_LIBRARY_PATH="$out" "$out/test-policy" "$@"
