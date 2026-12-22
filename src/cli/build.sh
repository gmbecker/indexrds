#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT_DIR"

R_INC="${R_INC:-$(Rscript --vanilla -e 'cat(R.home("include"))')}"
CC="${CC:-cc}"
CFLAGS="${CFLAGS:--std=gnu11 -O2 -Wall -Wextra -Wstrict-aliasing=2}"
OUT="${OUT:-src/cli/rdsi_str}"

"$CC" $CFLAGS -Isrc -I"$R_INC" \
    src/cli/rdsi_str.c \
    src/indexrds.c \
    src/rdsipath.c \
    src/accessrds.c \
    src/extractrds.c \
    src/rdsi_files.c \
    src/index_compressed.c \
    -lz -o "$OUT"

echo "Built $OUT"
