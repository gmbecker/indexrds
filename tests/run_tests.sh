#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT_DIR"

R_INC="$(Rscript -e 'cat(R.home("include"))')"
CFLAGS="-g -O0 -fsanitize=undefined -Wall -Wextra -I${R_INC}"

mkdir -p tests/bin

echo "=== Building test binaries ==="
cc $CFLAGS tests/indextest.c src/indexrds.c -lz -o tests/bin/indextest
cc $CFLAGS tests/pathtest.c -o tests/bin/pathtest

echo ""
echo "=== 1. Valid RDS indexing test (EOF, 0 errors, exact table contents) ==="
./tests/bin/indextest tests/data/test.rds > tests/bin/test.rds.out
if diff -u tests/data/test.rds.expected tests/bin/test.rds.out; then
    echo "[PASS] tests/data/test.rds (exact EOF, 0 errors, golden table match)"
else
    echo "[FAIL] tests/data/test.rds output differs from tests/data/test.rds.expected"
    exit 1
fi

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
    out="$(./tests/bin/indextest "$file" 2>&1)"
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

check_corrupt tests/data/corrupt/01_bad_header_mode.rds    -4 0
check_corrupt tests/data/corrupt/02_bad_header_nl.rds      -3 0
check_corrupt tests/data/corrupt/03_trunc_header.rds       -1 10
check_corrupt tests/data/corrupt/04_unknown_sxp.rds        -4 31
check_corrupt tests/data/corrupt/05_neg_vec_len.rds        -3 55
check_corrupt tests/data/corrupt/06_trunc_mid_vec.rds      -1 67
check_corrupt tests/data/corrupt/07_bad_char_len.rds       -3 127
check_corrupt tests/data/corrupt/08_bad_ref_zero.rds       -3 35
check_corrupt tests/data/corrupt/09_trunc_attribs.rds      -1 847
check_corrupt tests/data/corrupt/10_bad_bc_nreps.rds       -3 663
check_corrupt tests/data/corrupt/11_bad_names_char_len.rds -3 829

echo "Corrupt RDS summary: $corrupt_pass passed, $corrupt_fail failed"

echo ""
echo "=== 3. RDSIPath parser tests (errors + exact AST contents) ==="
./tests/bin/pathtest -v > tests/bin/pathtest.out
if diff -u tests/data/pathtest.expected tests/bin/pathtest.out; then
    echo "[PASS] pathtest -v (32/32 cases + golden AST match)"
else
    echo "[FAIL] pathtest -v output differs from tests/data/pathtest.expected"
    exit 1
fi

if [ "$corrupt_fail" -ne 0 ]; then
    exit 1
fi
