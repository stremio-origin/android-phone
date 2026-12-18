#!/bin/bash
# tests/setsync/run.sh : E2EE AES-256-GCM cloud settings sync, LWW merge & TV<->Phone Handoff
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; mkdir -p "$ROOT/build"
cc -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-unused-parameter -O1 -g ${SB_ASAN:+-fsanitize=address,undefined} \
  -I"$ROOT/tests/stub" -I"$ROOT/src" -I"$ROOT/third_party/cjson" -I"$ROOT/third_party/crypto" \
  "$ROOT/tests/setsync/test_setsync.c" "$ROOT/src/core/setsync.c" \
  "$ROOT/third_party/cjson/cJSON.c" \
  "$ROOT/third_party/crypto/sbcrypto.c" "$ROOT/third_party/crypto/sha256.c" "$ROOT/third_party/crypto/aes.c" \
  -lm -o "$ROOT/build/setsync_test"
"$ROOT/build/setsync_test"
