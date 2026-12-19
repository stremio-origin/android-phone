#!/bin/bash
# tests/mkvpeek/run.sh : lightweight MKV header peek EBML parser, DV/audio/sub detection, SeekHead & LRU
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; mkdir -p "$ROOT/build"
cc -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-unused-parameter -O1 -g ${SB_ASAN:+-fsanitize=address,undefined} \
  -I"$ROOT/tests/stub" -I"$ROOT/src" \
  "$ROOT/tests/mkvpeek/test_mkvpeek.c" "$ROOT/src/core/mkvpeek.c" \
  -lpthread -o "$ROOT/build/mkvpeek_test"
"$ROOT/build/mkvpeek_test"
