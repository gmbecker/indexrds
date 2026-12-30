#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
R_ONLY=0
OUT_DIR="/tmp/indexrds_cov_html"

for arg in "$@"; do
  case "$arg" in
    --r-only) R_ONLY=1 ;;
    -h|--help)
      echo "Usage: $0 [--r-only] [OUT_DIR]"
      exit 0
      ;;
    *) OUT_DIR="$arg" ;;
  esac
done

WORK_DIR="$(mktemp -d /tmp/indexrds_cov.XXXXXX)"
cleanup() {
  rm -rf "$WORK_DIR"
  rm -f "$REPO_ROOT"/src/*.o "$REPO_ROOT"/src/*.so
  rm -rf "$REPO_ROOT/src/src_tests/bin"
}
trap cleanup EXIT

if command -v xcrun >/dev/null 2>&1; then
  LLVM_PROFDATA="$(xcrun --find llvm-profdata)"
  LLVM_COV="$(xcrun --find llvm-cov)"
else
  LLVM_PROFDATA="$(command -v llvm-profdata)"
  LLVM_COV="$(command -v llvm-cov)"
fi

cat > "$WORK_DIR/Makevars" <<'EOF'
CFLAGS += -O0 -g -fprofile-instr-generate -fcoverage-mapping
SHLIB_LDFLAGS += -fprofile-instr-generate
EOF

mkdir -p "$WORK_DIR/rlib" "$OUT_DIR"

echo "==> Installing instrumented package into temporary library..."
R_MAKEVARS_USER="$WORK_DIR/Makevars" \
  R CMD INSTALL --preclean --clean -l "$WORK_DIR/rlib" "$REPO_ROOT"

echo "==> Running R test suite..."
LLVM_PROFILE_FILE="$WORK_DIR/r-%m-%p.profraw" \
  R_LIBS="$WORK_DIR/rlib" \
  Rscript "$REPO_ROOT/tests/tinytest.R"

SO_PATH="$WORK_DIR/rlib/indexrds/libs/indexrds.so"
COV_OBJECTS=("$SO_PATH")

if [ "$R_ONLY" -eq 0 ]; then
  echo "==> Running C test suite (instrumented)..."
  R_MAKEVARS_USER="$WORK_DIR/Makevars" \
    PKG_FLAGS="-O0 -g -fprofile-instr-generate -fcoverage-mapping -fsanitize=undefined -Wall -Wextra -Wstrict-aliasing=2" \
    CFLAGS="-std=gnu11 -O0 -g -fprofile-instr-generate -fcoverage-mapping -Wall -Wextra -Wstrict-aliasing=2" \
    LLVM_PROFILE_FILE="$WORK_DIR/c-%m-%p.profraw" \
    bash "$REPO_ROOT/src/src_tests/run_tests.sh" --keep-outputs

  cp "$REPO_ROOT/src/src_tests/bin/libindexrds.so" "$WORK_DIR/libindexrds.so"
  cp "$REPO_ROOT/src/src_tests/bin/rdsi" "$WORK_DIR/rdsi"
  COV_OBJECTS+=(-object "$WORK_DIR/libindexrds.so" -object "$WORK_DIR/rdsi")
fi

echo "==> Merging profile data..."
"$LLVM_PROFDATA" merge -sparse "$WORK_DIR"/*.profraw \
  -o "$WORK_DIR/indexrds.profdata"

echo ""
if [ "$R_ONLY" -eq 1 ]; then
  echo "==> C Coverage Summary (R tests only):"
else
  echo "==> C Coverage Summary (R tests + C/CLI tests):"
fi
"$LLVM_COV" report "${COV_OBJECTS[@]}" \
  -instr-profile="$WORK_DIR/indexrds.profdata" \
  -ignore-filename-regex='src/src_tests/'

"$LLVM_COV" show "${COV_OBJECTS[@]}" \
  -instr-profile="$WORK_DIR/indexrds.profdata" \
  -ignore-filename-regex='src/src_tests/' \
  -format=html \
  -output-dir="$OUT_DIR" \
  -show-line-counts-or-regions

echo ""
echo "HTML report written to: $OUT_DIR/index.html"
