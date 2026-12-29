#!/usr/bin/env bash
set -euo pipefail

clang++ -std=c++20 -Iinclude -Ishared tests/overrides.cpp -o "$RUNNER_TEMP/test-overrides"
"$RUNNER_TEMP/test-overrides"
bash tests/Passthrough/run.sh

qpm2 qmod zip
qpm2 qpkg --no-build graphicstweaks.qpkg --offline
unzip -p GraphicsTweaks.qmod libgraphicstweaks.so | cmp - build/libgraphicstweaks.so
unzip -p GraphicsTweaks.qmod mod.json | jq -e --arg version "$(jq -r .version qpm2.json)" '
  .id == "graphicstweaks" and .version == $version and
  .packageId == "com.beatgames.beatsaber" and .packageVersion == "1.47.0_38915" and
  .modFiles == ["libgraphicstweaks.so"]'
for symbol in GT_GetStateV1 GT_SetOverridesV1 GT_ClearOverridesV1 GraphicsTweaks_OnSeeThroughPassthroughChanged; do
  nm -D --defined-only build/libgraphicstweaks.so | grep " $symbol$"
done

python3 tests/consumer.py graphicstweaks.qpkg
cp build/debug/libgraphicstweaks.so build/debug_libgraphicstweaks.so
