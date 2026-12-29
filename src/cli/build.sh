#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT_DIR"

R_INC="${R_INC:-$(Rscript --vanilla -e 'cat(R.home("include"))')}"
LZMA_CFLAGS="${LZMA_CFLAGS:-$(pkg-config --cflags liblzma 2>/dev/null || true)}"
LZMA_LIBS="${LZMA_LIBS:-$(pkg-config --libs liblzma 2>/dev/null || echo -llzma)}"
CC="${CC:-cc}"
CFLAGS="${CFLAGS:--std=gnu11 -O2 -Wall -Wextra -Wstrict-aliasing=2}"
OUT="${OUT:-src/cli/rdsi}"

"$CC" $CFLAGS -Isrc -I"$R_INC" $LZMA_CFLAGS \
    src/cli/rdsi.c \
    src/indexrds.c \
    src/rdsipath.c \
    src/accessrds.c \
    src/extractrds.c \
    src/inspectrds.c \
    src/rdsi_files.c \
    src/index_compressed.c \
    -lz -lbz2 $LZMA_LIBS -o "$OUT"

echo "Built $OUT"
