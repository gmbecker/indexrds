#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<EOF
Usage: $0 [OPTIONS]

Build the core libindexrds shared library, test binaries, and standalone CLI,
then run all 9 C and R test sections.

Options:
  --compile-only      Build libindexrds.so, test binaries, and rdsi_str CLI
                      only; skip running tests.
  --keep-outputs      Keep compiled object files and src/src_tests/bin/ after
                      the run instead of cleaning them up.
  --max-errors=N      Halt at the end of the current atomic test block once N
                      or more total individual test failures have accumulated.
                      N=0 (default) runs all 9 sections and reports every
                      failure before exiting.
  --fail-fast         Alias for --max-errors=1 (halt after the first failing
                      test block).
  -h, --help          Show this help message and exit.

Environment:
  PKG_FLAGS           Override default compiler flags.
EOF
}

keep_outputs=0
compile_only=0
max_errors=0
for arg in "$@"; do
    case "$arg" in
        --keep-outputs) keep_outputs=1 ;;
        --compile-only) compile_only=1 ;;
        --fail-fast)    max_errors=1 ;;
        --max-errors=*)
            max_errors="${arg#--max-errors=}"
            if ! [[ "$max_errors" =~ ^[0-9]+$ ]]; then
                echo "Invalid --max-errors value: $max_errors (expected non-negative integer)" >&2
                exit 2
            fi
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown argument: $arg" >&2
            usage >&2
            exit 2
            ;;
    esac
done

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT_DIR"

R_INC="$(Rscript --vanilla -e 'cat(R.home("include"))')"
PKG_FLAGS="${PKG_FLAGS:--g -O2 -fsanitize=undefined -Wall -Wextra -Wstrict-aliasing=2}"
CFLAGS="${PKG_FLAGS} -I${R_INC}"
SHLIB="src/src_tests/bin/libindexrds.so"
LINK_FLAGS="-Lsrc/src_tests/bin -lindexrds -Wl,-rpath,${ROOT_DIR}/src/src_tests/bin -lz"
CORE_SRCS=(src/indexrds.c src/rdsipath.c src/accessrds.c src/extractrds.c src/rdsi_files.c src/index_compressed.c)
CORE_OBJS=("${CORE_SRCS[@]/%.c/.o}")

mkdir -p src/src_tests/bin

echo "=== Building core shared library via R CMD SHLIB ==="
rm -f "${CORE_OBJS[@]}" "$SHLIB"
PKG_CFLAGS="$PKG_FLAGS" PKG_LIBS="-lz -fsanitize=undefined" \
    R CMD SHLIB -o "$SHLIB" "${CORE_SRCS[@]}"

echo "=== Building test binaries ==="
for t in indextest validatetest pathtest accesstest extracttest rdsifiletest; do
    cc $CFLAGS "src/src_tests/${t}.c" $LINK_FLAGS -o "src/src_tests/bin/${t}"
done

cleanup() {
    if [ "$keep_outputs" -eq 0 ]; then
        rm -f "${CORE_OBJS[@]}"
        rm -rf src/src_tests/bin
    fi
}

if [ "$compile_only" -eq 1 ]; then
    OUT="src/src_tests/bin/rdsi_str" ./src/cli/build.sh
    echo "Compile-only check passed."
    cleanup
    exit 0
fi

suite_fails=0
failed_items=()
record_fail() {
    local desc="$1"
    local count="${2:-1}"
    [ "$count" -lt 1 ] && count=1
    suite_fails=$((suite_fails + count))
    failed_items+=("$desc ($count failure(s))")
    if [ "$max_errors" -gt 0 ] && [ "$suite_fails" -ge "$max_errors" ]; then
        echo ""
        echo "=== Suite summary: HALTED with $suite_fails individual failure(s) (--max-errors=$max_errors) ==="
        for item in "${failed_items[@]}"; do
            echo "  - $item"
        done
        cleanup
        exit 1
    fi
}

run_test_block() {
    local label="$1"
    shift
    local out_file="src/src_tests/bin/block.out"
    set +e
    "$@" > "$out_file" 2>&1
    local rc=$?
    set -e
    cat "$out_file"
    if [ "$rc" -ne 0 ]; then
        local n_fails
        n_fails="$(grep -c '^\[FAIL\]' "$out_file" || true)"
        [ "$n_fails" -lt 1 ] && n_fails=1
        rm -f "$out_file"
        record_fail "$label" "$n_fails"
        return
    fi
    rm -f "$out_file"
}

echo ""
echo "=== 1. Valid RDS/RData indexing tests (EOF, 0 errors, golden table contents) ==="
for f in \
    src/src_tests/data/test.rds \
    src/src_tests/data/grow_test.rds \
    src/src_tests/data/str_dedup_test.rds \
    src/src_tests/data/lm_test.rds \
    src/src_tests/data/test.RData \
    src/src_tests/data/test_v2.rds \
    src/src_tests/data/test_v2.RData; do
    base="$(basename "$f")"
    out_file="src/src_tests/bin/${base}.out"
    set +e
    ./src/src_tests/bin/indextest "$f" > "$out_file" 2>&1
    rc=$?
    set -e
    if [ "$rc" -ne 0 ]; then
        echo "[FAIL] $f indexing failed (rc=$rc):"
        cat "$out_file"
        record_fail "section 1: $f (rc=$rc)"
    elif [ -f "${f}.expected" ]; then
        if diff -u "${f}.expected" "$out_file"; then
            echo "[PASS] $f (exact EOF, 0 errors, golden table match)"
        else
            echo "[FAIL] $f output differs from ${f}.expected"
            record_fail "section 1: $f golden diff"
        fi
    else
        echo "[PASS] $f (exact EOF, 0 errors)"
    fi
done

echo ""
echo "=== 2. Expected error (corrupt & unsupported) RDS/RData tests ==="
corrupt_pass=0
corrupt_fail=0

while IFS=$'\t' read -r file expect_code expect_off; do
    [[ -z "$file" || "$file" == \#* ]] && continue
    set +e
    out="$(./src/src_tests/bin/indextest "$file" 2>&1)"
    rc=$?
    set -e
    if [ "$expect_code" = "stream_reject" ]; then
        if [ "$rc" -ne 0 ] && printf '%s\n' "$out" | grep -q 'Failed to open stream'; then
            printf '[PASS] %-45s rejected by create_rdsi_stream\n' "$file"
            corrupt_pass=$((corrupt_pass + 1))
        else
            printf '[FAIL] %-45s rc=%d (expected stream open rejection)\n' "$file" "$rc"
            corrupt_fail=$((corrupt_fail + 1))
        fi
    else
        got_code="$(printf '%s\n' "$out" | awk '/first_error\.code:/ {print $2; exit}')"
        got_off="$(printf '%s\n' "$out" | awk '/first_error\.offset:/ {print $2; exit}')"
        if [ "$rc" -ne 0 ] && [ "$got_code" = "$expect_code" ] && [ "$got_off" = "$expect_off" ]; then
            printf '[PASS] %-45s code=%s off=%s\n' "$file" "$got_code" "$got_off"
            corrupt_pass=$((corrupt_pass + 1))
        else
            printf '[FAIL] %-45s rc=%d code=%s (exp %s) off=%s (exp %s)\n' \
                "$file" "$rc" "$got_code" "$expect_code" "$got_off" "$expect_off"
            corrupt_fail=$((corrupt_fail + 1))
        fi
    fi
done < src/src_tests/error_cases.tsv
echo "Error cases summary: $corrupt_pass passed, $corrupt_fail failed"
if [ "$corrupt_fail" -ne 0 ]; then
    record_fail "section 2: error_cases.tsv" "$corrupt_fail"
fi

echo ""
echo "=== 3. RDSIPath parser tests (errors + exact AST contents) ==="
pt_out="src/src_tests/bin/pathtest.out"
set +e
./src/src_tests/bin/pathtest -v > "$pt_out" 2>&1
pt_rc=$?
set -e
if [ "$pt_rc" -ne 0 ]; then
    echo "[FAIL] pathtest -v exited with rc=$pt_rc:"
    grep -E '^(\[FAIL\]|       |Summary:)' "$pt_out" || cat "$pt_out"
    pt_fails="$(grep -c '^\[FAIL\]' "$pt_out" || true)"
    [ "$pt_fails" -lt 1 ] && pt_fails=1
    record_fail "section 3: pathtest -v (rc=$pt_rc)" "$pt_fails"
elif diff -u src/src_tests/data/pathtest.expected "$pt_out"; then
    echo "[PASS] pathtest -v (54/54 cases + golden AST match)"
else
    echo "[FAIL] pathtest -v output differs from src/src_tests/data/pathtest.expected"
    record_fail "section 3: pathtest golden diff" 1
fi

echo ""
echo "=== 4. Structural index invariant validator tests ==="
run_test_block "section 4: validatetest" ./src/src_tests/bin/validatetest

echo ""
echo "=== 5. End-to-end RDSIPath traversal tests (accessrds) ==="
run_test_block "section 5: accesstest" ./src/src_tests/bin/accesstest

echo ""
echo "=== 6. End-to-end value extraction tests (extractrds + R readRDS/load) ==="
run_test_block "section 6: verify_extracts.R" \
    Rscript --vanilla src/src_tests/verify_extracts.R \
    src/src_tests/extract_cases.tsv \
    ./src/src_tests/bin/extracttest \
    src/src_tests/bin/extracted_tmp.rds

echo ""
echo "=== 7. str_lite_index golden output, truncation & staleness tests ==="
check_str_golden() {
    local rds="$1" depth="$2" kids="$3" expected="$4" label="$5"
    local out_file="src/src_tests/bin/str_golden.out"
    set +e
    ./src/src_tests/bin/extracttest --str-dump "$rds" "$depth" "$kids" > "$out_file" 2>&1
    local rc=$?
    set -e
    if [ "$rc" -ne 0 ]; then
        printf '[FAIL] str_lite_index golden %-34s (rc=%d):\n' "$label" "$rc"
        cat "$out_file"
        rm -f "$out_file"
        record_fail "section 7: $label (rc=$rc)"
        return
    fi
    if diff -u "$expected" "$out_file"; then
        printf '[PASS] str_lite_index golden %-34s (%s)\n' "$label" "$expected"
    else
        printf '[FAIL] str_lite_index golden %-34s differs from %s\n' "$label" "$expected"
        rm -f "$out_file"
        record_fail "section 7: $label golden diff"
        return
    fi
    rm -f "$out_file"
}

check_str_golden src/src_tests/data/test.rds      10 0 src/src_tests/data/str_test_rds.expected   "test.rds all SXPs (d=10,k=0)"
check_str_golden src/src_tests/data/grow_test.rds  0 4 src/src_tests/data/str_grow_d0_k4.expected "grow_test.rds root trunc (d=0,k=4)"
check_str_golden src/src_tests/data/grow_test.rds  1 1 src/src_tests/data/str_grow_d1_k1.expected "grow_test.rds 1 head/0 tail (k=1)"
check_str_golden src/src_tests/data/grow_test.rds  1 4 src/src_tests/data/str_grow_d1_k4.expected "grow_test.rds even trunc (k=4)"
check_str_golden src/src_tests/data/grow_test.rds  1 5 src/src_tests/data/str_grow_d1_k5.expected "grow_test.rds odd trunc (k=5)"
check_str_golden src/src_tests/data/grow_test.rds  1 0 src/src_tests/data/str_grow_d1_k0.expected "grow_test.rds unlimited (k=0)"

run_test_block "section 7: extracttest --str-tests" \
    ./src/src_tests/bin/extracttest --str-tests src/src_tests/data/grow_test.rds

run_test_block "section 7: extracttest --dup-name-tests" \
    ./src/src_tests/bin/extracttest --dup-name-tests src/src_tests/data/dup_names.rds

echo ""
echo "=== 8. .rdsi file persistence round-trip & corruption tests ==="
run_test_block "section 8: rdsifiletest" ./src/src_tests/bin/rdsifiletest

echo ""
echo "=== 9. Standalone rdsi_str CLI tests ==="
cli_fail=0
if ! OUT="src/src_tests/bin/rdsi_str" ./src/cli/build.sh; then
    echo "[FAIL] building standalone rdsi_str CLI failed"
    record_fail "section 9: rdsi_str build"
else
    check_cli_golden() {
        local expected="$1" label="$2"
        shift 2
        local cli_out="src/src_tests/bin/rdsi_str.out"
        set +e
        ./src/src_tests/bin/rdsi_str "$@" > "$cli_out" 2>&1
        local rc=$?
        set -e
        if [ "$rc" -ne 0 ]; then
            printf '[FAIL] %s (rc=%d):\n' "$label" "$rc"
            cat "$cli_out"
            cli_fail=$((cli_fail + 1))
        elif diff -u "$expected" "$cli_out"; then
            printf '[PASS] %s\n' "$label"
        else
            printf '[FAIL] %s\n' "$label"
            cli_fail=$((cli_fail + 1))
        fi
        rm -f "$cli_out"
    }

    check_cli_golden src/src_tests/data/str_test_rds.expected \
        "rdsi_str test.rds matches str_test_rds.expected" \
        -d 10 -k 0 src/src_tests/data/test.rds
    check_cli_golden src/src_tests/data/str_test_wildcard.expected \
        "rdsi_str wildcard -p /*[@class] matches str_test_wildcard.expected" \
        -d 1 -p '/*[@class]' src/src_tests/data/test.rds

    if ./src/src_tests/bin/rdsi_str src/src_tests/data/corrupt/01_bad_header_mode.rds > /dev/null 2>&1; then
        printf '[FAIL] rdsi_str corrupt RDS unexpectedly exited 0\n'
        cli_fail=$((cli_fail + 1))
    else
        printf '[PASS] rdsi_str rejects corrupt RDS with non-zero exit\n'
    fi

    if [ "$cli_fail" -ne 0 ]; then
        record_fail "section 9: rdsi_str CLI" "$cli_fail"
    fi
fi

echo ""
if [ "$suite_fails" -ne 0 ]; then
    echo "=== Suite summary: FAILED ($suite_fails individual failure(s)) ==="
    for item in "${failed_items[@]}"; do
        echo "  - $item"
    done
    cleanup
    exit 1
fi

echo "=== Suite summary: ALL 9 SECTIONS PASSED ==="
cleanup
