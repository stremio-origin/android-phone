#!/bin/bash
# tests/core_safety/run.sh : regression tests for parental.c zero-init/caching and credits.c Tiffara snprintf clamping
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; mkdir -p "$ROOT/build"
cc -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-unused-parameter -O1 -g ${SB_ASAN:+-fsanitize=address,undefined} \
  -I"$ROOT/src" -I"$ROOT/third_party/cjson" \
  "$ROOT/tests/core_safety/test_core_safety.c" "$ROOT/src/core/parental.c" "$ROOT/src/core/credits.c" \
  "$ROOT/third_party/cjson/cJSON.c" \
  -lm -o "$ROOT/build/core_safety_test"
"$ROOT/build/core_safety_test"
