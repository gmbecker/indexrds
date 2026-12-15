#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT_DIR"

R_INC="$(Rscript -e 'cat(R.home("include"))')"
PKG_FLAGS="${PKG_FLAGS:--g -O2 -fsanitize=undefined -Wall -Wextra -Wstrict-aliasing=2}"
CFLAGS="${PKG_FLAGS} -I${R_INC}"
SHLIB="src/src_tests/bin/libindexrds.so"
LINK_FLAGS="-Lsrc/src_tests/bin -lindexrds -Wl,-rpath,${ROOT_DIR}/src/src_tests/bin -lz"

mkdir -p src/src_tests/bin

echo "=== Building core shared library via R CMD SHLIB ==="
rm -f src/indexrds.o src/rdsipath.o src/accessrds.o "$SHLIB"
PKG_CFLAGS="$PKG_FLAGS" PKG_LIBS="-lz -fsanitize=undefined" \
    R CMD SHLIB -o "$SHLIB" src/indexrds.c src/rdsipath.c src/accessrds.c

echo "=== Building test binaries ==="
cc $CFLAGS src/src_tests/indextest.c    $LINK_FLAGS -o src/src_tests/bin/indextest
cc $CFLAGS src/src_tests/validatetest.c $LINK_FLAGS -o src/src_tests/bin/validatetest
cc $CFLAGS src/src_tests/pathtest.c     $LINK_FLAGS -o src/src_tests/bin/pathtest
cc $CFLAGS src/src_tests/accesstest.c   $LINK_FLAGS -o src/src_tests/bin/accesstest

echo ""
echo "=== 1. Valid RDS indexing tests (EOF, 0 errors, exact table contents) ==="
for rds in src/src_tests/data/test.rds src/src_tests/data/grow_test.rds; do
    base="$(basename "$rds")"
    ./src/src_tests/bin/indextest "$rds" > "src/src_tests/bin/${base}.out"
    if diff -u "${rds}.expected" "src/src_tests/bin/${base}.out"; then
        echo "[PASS] $rds (exact EOF, 0 errors, golden table match)"
    else
        echo "[FAIL] $rds output differs from ${rds}.expected"
        exit 1
    fi
done

echo ""
echo "=== 2. Corrupted RDS tests ==="
corrupt_pass=0
corrupt_fail=0

check_corrupt() {
    local file="$1"
    local expect_code="$2"
    local expect_off="$3"
    local out
    set +e
    out="$(./src/src_tests/bin/indextest "$file" 2>&1)"
    local rc=$?
    set -e
    local got_code got_off
    got_code="$(printf '%s\n' "$out" | grep -a 'first_error.code:' | awk '{print $2}')"
    got_off="$(printf '%s\n' "$out" | grep -a 'first_error.offset:' | awk '{print $2}')"
    if [ "$rc" -ne 0 ] && [ "$got_code" = "$expect_code" ] && [ "$got_off" = "$expect_off" ]; then
        printf '[PASS] %-38s code=%s off=%s\n' "$file" "$got_code" "$got_off"
        corrupt_pass=$((corrupt_pass + 1))
    else
        printf '[FAIL] %-38s rc=%d code=%s (exp %s) off=%s (exp %s)\n' \
            "$file" "$rc" "$got_code" "$expect_code" "$got_off" "$expect_off"
        corrupt_fail=$((corrupt_fail + 1))
    fi
}

check_corrupt src/src_tests/data/corrupt/01_bad_header_mode.rds    -4 0
check_corrupt src/src_tests/data/corrupt/02_bad_header_nl.rds      -3 0
check_corrupt src/src_tests/data/corrupt/03_trunc_header.rds       -1 10
check_corrupt src/src_tests/data/corrupt/04_unknown_sxp.rds        -4 31
check_corrupt src/src_tests/data/corrupt/05_neg_vec_len.rds        -3 55
check_corrupt src/src_tests/data/corrupt/06_trunc_mid_vec.rds      -1 67
check_corrupt src/src_tests/data/corrupt/07_bad_char_len.rds       -3 127
check_corrupt src/src_tests/data/corrupt/08_bad_ref_zero.rds       -3 35
check_corrupt src/src_tests/data/corrupt/09_trunc_attribs.rds      -1 847
check_corrupt src/src_tests/data/corrupt/10_bad_bc_nreps.rds       -3 663
check_corrupt src/src_tests/data/corrupt/11_bad_names_char_len.rds -3 829

echo "Corrupt RDS summary: $corrupt_pass passed, $corrupt_fail failed"

echo ""
echo "=== 3. RDSIPath parser tests (errors + exact AST contents) ==="
./src/src_tests/bin/pathtest -v > src/src_tests/bin/pathtest.out
if diff -u src/src_tests/data/pathtest.expected src/src_tests/bin/pathtest.out; then
    echo "[PASS] pathtest -v (50/50 cases + golden AST match)"
else
    echo "[FAIL] pathtest -v output differs from src/src_tests/data/pathtest.expected"
    exit 1
fi

echo ""
echo "=== 4. Structural index invariant validator tests ==="
./src/src_tests/bin/validatetest

echo ""
echo "=== 5. End-to-end RDSIPath traversal tests (accessrds) ==="
./src/src_tests/bin/accesstest

if [ "$corrupt_fail" -ne 0 ]; then
    exit 1
fi
