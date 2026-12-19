#!/bin/bash
# tests/addonhealth/run.sh : addon speed/health monitor, circuit breaker, LRU & probe benchmark
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; mkdir -p "$ROOT/build"
cc -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-unused-parameter -O1 -g ${SB_ASAN:+-fsanitize=address,undefined} \
  -I"$ROOT/src" -I"$ROOT/third_party/cjson" \
  "$ROOT/tests/addonhealth/test_addonhealth.c" "$ROOT/src/core/addonhealth.c" "$ROOT/third_party/cjson/cJSON.c" \
  -lm -o "$ROOT/build/addonhealth_test"
"$ROOT/build/addonhealth_test"
