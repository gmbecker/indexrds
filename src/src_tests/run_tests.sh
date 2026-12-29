#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<EOF
Usage: $0 [OPTIONS]

Build the core libindexrds shared library, test binaries, and standalone CLI,
then run all 9 C test sections.

Options:
  --compile-only      Build libindexrds.so, test binaries, and rdsi CLI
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
LZMA_CFLAGS="$(pkg-config --cflags liblzma 2>/dev/null || true)"
LZMA_LIBS="$(pkg-config --libs liblzma 2>/dev/null || echo -llzma)"
PKG_FLAGS="${PKG_FLAGS:--g -O2 -fsanitize=undefined -Wall -Wextra -Wstrict-aliasing=2}"
CFLAGS="${PKG_FLAGS} -I${R_INC} ${LZMA_CFLAGS}"
SHLIB="src/src_tests/bin/libindexrds.so"
LINK_FLAGS="-Lsrc/src_tests/bin -lindexrds -Wl,-rpath,${ROOT_DIR}/src/src_tests/bin -lz -lbz2 ${LZMA_LIBS}"
CORE_SRCS=(src/indexrds.c src/rdsipath.c src/accessrds.c src/extractrds.c src/inspectrds.c src/rdsi_files.c src/index_compressed.c)
CORE_OBJS=("${CORE_SRCS[@]/%.c/.o}")

mkdir -p src/src_tests/bin

echo "=== Building core shared library via R CMD SHLIB ==="
rm -f "${CORE_OBJS[@]}" "$SHLIB"
PKG_CPPFLAGS="$LZMA_CFLAGS" PKG_CFLAGS="$PKG_FLAGS" PKG_LIBS="-lz -lbz2 ${LZMA_LIBS} -fsanitize=undefined" \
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
    OUT="src/src_tests/bin/rdsi" ./src/cli/build.sh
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
{
    read -r _hdr
    while IFS=$'\t' read -r rel_file; do
        [[ -z "$rel_file" || "$rel_file" == \#* ]] && continue
        f="tests/test_data/${rel_file}"
        base="$(basename "$f")"
        exp_file="src/src_tests/data/${base}.expected"
        out_file="src/src_tests/bin/${base}.out"
        set +e
        ./src/src_tests/bin/indextest "$f" > "$out_file" 2>&1
        rc=$?
        set -e
        if [ "$rc" -ne 0 ]; then
            echo "[FAIL] $f indexing failed (rc=$rc):"
            cat "$out_file"
            record_fail "section 1: $f (rc=$rc)"
        elif [ -f "$exp_file" ]; then
            if diff -u "$exp_file" "$out_file"; then
                echo "[PASS] $f (exact EOF, 0 errors, golden table match)"
            else
                echo "[FAIL] $f output differs from $exp_file"
                record_fail "section 1: $f golden diff"
            fi
        else
            echo "[PASS] $f (exact EOF, 0 errors)"
        fi
    done
} < tests/test_data/index_cases.tsv

echo ""
echo "=== 2. Expected error (corrupt & unsupported) RDS/RData tests ==="
corrupt_pass=0
corrupt_fail=0

{
    read -r _hdr
    while IFS=$'\t' read -r rel_file expect_code expect_off; do
        [[ -z "$rel_file" || "$rel_file" == \#* ]] && continue
        file="tests/test_data/${rel_file}"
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
    done
} < tests/test_data/error_cases.tsv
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
    pt_summary="$(grep '^Summary:' "$pt_out" || true)"
    echo "[PASS] pathtest -v ($pt_summary + golden AST match)"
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
echo "=== 6. End-to-end C extraction & chunked streaming tests (extractrds) ==="
run_test_block "section 6: extracttest --chunk-tests" \
    ./src/src_tests/bin/extracttest --chunk-tests \
    tests/test_data/rdsipath_cases.tsv \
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

{
    read -r _hdr
    while IFS=$'\t' read -r label fixture rdsipath depth kids exp_file; do
        [[ -z "$label" || "$label" == \#* ]] && continue
        [ "$rdsipath" != "-" ] && continue
        check_str_golden "tests/test_data/${fixture}" "$depth" "$kids" "tests/test_data/${exp_file}" "$label"
    done
} < tests/test_data/str_cases.tsv

run_test_block "section 7: extracttest --str-tests" \
    ./src/src_tests/bin/extracttest --str-tests tests/test_data/grow_test.rds

run_test_block "section 7: extracttest --dup-name-tests" \
    ./src/src_tests/bin/extracttest --dup-name-tests tests/test_data/dup_names.rds

echo ""
echo "=== 8. .rdsi file persistence round-trip & corruption tests ==="
run_test_block "section 8: rdsifiletest" ./src/src_tests/bin/rdsifiletest

echo ""
echo "=== 9. Standalone rdsi CLI suite tests ==="
cli_fail=0
if ! OUT="src/src_tests/bin/rdsi" ./src/cli/build.sh; then
    echo "[FAIL] building standalone rdsi CLI failed"
    record_fail "section 9: rdsi build"
else
    RDSI_BIN="./src/src_tests/bin/rdsi"

    check_cli_golden() {
        local expected="$1" label="$2"
        shift 2
        local cli_out="src/src_tests/bin/rdsi.out"
        set +e
        "$RDSI_BIN" "$@" > "$cli_out" 2>&1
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

    check_cli_rc() {
        local want_rc="$1" label="$2"
        shift 2
        local cli_out="src/src_tests/bin/rdsi.out"
        set +e
        "$RDSI_BIN" "$@" > "$cli_out" 2>&1
        local rc=$?
        set -e
        if [ "$rc" -eq "$want_rc" ]; then
            printf '[PASS] %s\n' "$label"
        else
            printf '[FAIL] %s (got rc=%d, want %d):\n' "$label" "$rc" "$want_rc"
            cat "$cli_out"
            cli_fail=$((cli_fail + 1))
        fi
        rm -f "$cli_out"
    }

    check_cli_stdout_rc() {
        local want_rc="$1" want_out="$2" label="$3"
        shift 3
        local cli_out="src/src_tests/bin/rdsi.out"
        set +e
        "$RDSI_BIN" "$@" > "$cli_out" 2>&1
        local rc=$?
        set -e
        local got_out
        got_out="$(cat "$cli_out")"
        if [ "$rc" -ne "$want_rc" ] || [ "$got_out" != "$want_out" ]; then
            printf '[FAIL] %s (rc=%d want=%d, got=%q want=%q)\n' "$label" "$rc" "$want_rc" "$got_out" "$want_out"
            cli_fail=$((cli_fail + 1))
        else
            printf '[PASS] %s\n' "$label"
        fi
        rm -f "$cli_out"
    }

    # 9a. Top-level dispatch (expected pass & fail)
    check_cli_rc 0 "rdsi -h exits 0" -h
    check_cli_rc 0 "rdsi --help exits 0" --help
    check_cli_rc 0 "rdsi help exits 0" help
    check_cli_rc 2 "rdsi with no args exits 2"
    check_cli_rc 2 "rdsi unknown subcommand exits 2" bogus tests/test_data/test.rds

    # 9b. rdsi inspect / str alias (expected pass & fail)
    check_cli_golden tests/test_data/str_test_rds.expected \
        "rdsi inspect test.rds matches str_test_rds.expected" \
        inspect -d 10 -k 0 tests/test_data/test.rds
    check_cli_golden tests/test_data/str_test_rds.expected \
        "rdsi str alias matches str_test_rds.expected" \
        str -d 10 -k 0 tests/test_data/test.rds
    check_cli_golden tests/test_data/str_test_wildcard.expected \
        "rdsi inspect wildcard -p /*[@class] matches str_test_wildcard.expected" \
        inspect -d 1 -p '/*[@class]' tests/test_data/test.rds
    check_cli_rc 0 "rdsi inspect -h exits 0" inspect -h
    check_cli_rc 0 "rdsi inspect on gzip RDS exits 0" inspect tests/test_data/test_gz.rds
    check_cli_rc 0 "rdsi inspect on bgzf RDS exits 0" inspect tests/test_data/multi_bgzf.rds
    check_cli_rc 0 "rdsi inspect on bzip2 RDS exits 0" inspect tests/test_data/multi_bz2.rds
    check_cli_rc 0 "rdsi inspect on xz RDS exits 0" inspect tests/test_data/multi_xz.rds
    check_cli_rc 1 "rdsi inspect rejects corrupt RDS (rc=1)" \
        inspect tests/test_data/corrupt/01_bad_header_mode.rds
    check_cli_rc 1 "rdsi inspect rejects missing file (rc=1)" \
        inspect tests/test_data/no_such_file.rds
    check_cli_rc 1 "rdsi inspect rejects invalid RDSIPath (rc=1)" \
        inspect -p '//[bad' tests/test_data/test.rds
    check_cli_rc 2 "rdsi inspect rejects invalid -d value (rc=2)" \
        inspect -d abc tests/test_data/test.rds
    check_cli_rc 2 "rdsi inspect rejects invalid -k value (rc=2)" \
        inspect -k -5 tests/test_data/test.rds
    check_cli_rc 2 "rdsi inspect rejects missing file arg (rc=2)" inspect

    # 9c. rdsi paths (expected pass & fail)
    check_cli_rc 0 "rdsi paths -h exits 0" paths -h
    check_cli_rc 0 "rdsi paths default full listing exits 0" \
        paths tests/test_data/test.rds
    check_cli_stdout_rc 0 $'/s3\n/s4' "rdsi paths resolves /*[@class] on test.rds" \
        paths -p '/*[@class]' tests/test_data/test.rds
    check_cli_stdout_rc 0 "2" "rdsi paths -c counts matches for /*[@class]" \
        paths -c -p '/*[@class]' tests/test_data/test.rds
    check_cli_rc 0 "rdsi paths -q exits 0 when path exists" \
        paths -q -p '/s4' tests/test_data/test.rds
    check_cli_rc 0 "rdsi paths -r recurses under match" \
        paths -r -p '/fn' tests/test_data/test.rds
    check_cli_rc 0 "rdsi paths -d 1 lists depth-1 children" \
        paths -d 1 -p '/' tests/test_data/test.rds
    check_cli_rc 1 "rdsi paths -q exits 1 when path does not exist" \
        paths -q -p '/no_such_element' tests/test_data/test.rds
    check_cli_stdout_rc 1 "0" "rdsi paths -c prints 0 and exits 1 when no matches" \
        paths -c -p '/no_such_element' tests/test_data/test.rds
    check_cli_rc 2 "rdsi paths exits 2 on invalid path syntax" \
        paths -p '//[bad' tests/test_data/test.rds
    check_cli_rc 2 "rdsi paths rejects invalid -d value (rc=2)" \
        paths -d nope tests/test_data/test.rds
    check_cli_rc 2 "rdsi paths rejects missing file (rc=2)" \
        paths -q -p '/' tests/test_data/no_such_file.rds
    check_cli_rc 2 "rdsi paths rejects corrupt RDS (rc=2)" \
        paths -q -p '/' tests/test_data/corrupt/01_bad_header_mode.rds
    check_cli_rc 2 "rdsi paths rejects missing file arg (rc=2)" paths

    # 9d. rdsi extract (expected pass & fail)
    cli_ext_list="src/src_tests/bin/cli_ext_list.rds"
    cli_ext_empty="src/src_tests/bin/cli_ext_empty.rds"
    cli_ext_single="src/src_tests/bin/cli_ext_single.rds"
    cli_ext_stdout="src/src_tests/bin/cli_ext_stdout.rds"
    check_cli_rc 0 "rdsi extract -h exits 0" extract -h
    check_cli_rc 0 "rdsi extract multi-match list to file" \
        extract -p '/*[@class]' -o "$cli_ext_list" tests/test_data/test.rds
    check_cli_stdout_rc 0 "2" "rdsi extract multi-match RDS contains 2 elements" \
        paths -c -p '/*' "$cli_ext_list"
    check_cli_rc 0 "rdsi extract 0-match list writes empty list RDS" \
        extract -p '/no_such_element' -o "$cli_ext_empty" tests/test_data/test.rds
    check_cli_stdout_rc 1 "0" "rdsi extract 0-match RDS contains 0 elements" \
        paths -c -p '/*' "$cli_ext_empty"
    check_cli_rc 0 "rdsi extract -u single match from raw RDS" \
        extract -u -p '/int' -o "$cli_ext_single" tests/test_data/test.rds
    check_cli_rc 0 "rdsi extract -u single match from gzip RDS" \
        extract -u -p '/tail_val' -o "$cli_ext_single" tests/test_data/zran_multi_gz.rds
    check_cli_rc 0 "rdsi extract -u single match from bgzf RDS" \
        extract -u -p '/tail_val' -o "$cli_ext_single" tests/test_data/multi_bgzf.rds
    check_cli_rc 0 "rdsi extract -u single match from bzip2 RDS" \
        extract -u -p '/tail_val' -o "$cli_ext_single" tests/test_data/multi_bz2.rds
    check_cli_rc 0 "rdsi extract -u single match from xz RDS" \
        extract -u -p '/tail_val' -o "$cli_ext_single" tests/test_data/multi_xz.rds
    set +e
    "$RDSI_BIN" extract -u -p '/int' -o - tests/test_data/test.rds > "$cli_ext_stdout"
    rc_stdout=$?
    set -e
    if [ "$rc_stdout" -eq 0 ] && "$RDSI_BIN" paths -q -p '/' "$cli_ext_stdout"; then
        printf '[PASS] rdsi extract -o - writes valid RDS to stdout\n'
    else
        printf '[FAIL] rdsi extract -o - failed (rc=%d)\n' "$rc_stdout"
        cli_fail=$((cli_fail + 1))
    fi
    check_cli_rc 2 "rdsi extract -u rejects multi-match with exit 2" \
        extract -u -p '/*[@class]' -o "$cli_ext_single" tests/test_data/test.rds
    check_cli_rc 1 "rdsi extract -u rejects 0 matches with exit 1" \
        extract -u -p '/no_such_element' -o "$cli_ext_single" tests/test_data/test.rds
    check_cli_rc 2 "rdsi extract rejects missing -p (rc=2)" \
        extract -o "$cli_ext_single" tests/test_data/test.rds
    check_cli_rc 2 "rdsi extract rejects missing -o (rc=2)" \
        extract -p '/int' tests/test_data/test.rds
    check_cli_rc 2 "rdsi extract rejects invalid path syntax (rc=2)" \
        extract -p '//[bad' -o "$cli_ext_single" tests/test_data/test.rds
    check_cli_rc 1 "rdsi extract rejects missing input file (rc=1)" \
        extract -p '/int' -o "$cli_ext_single" tests/test_data/no_such_file.rds
    check_cli_rc 1 "rdsi extract rejects corrupt input RDS (rc=1)" \
        extract -p '/int' -o "$cli_ext_single" tests/test_data/corrupt/01_bad_header_mode.rds
    check_cli_rc 1 "rdsi extract rejects unwritable output path (rc=1)" \
        extract -p '/int' -o /nonexistent_dir_rdsi_test/out.rds tests/test_data/test.rds
    rm -f "$cli_ext_list" "$cli_ext_empty" "$cli_ext_single" "$cli_ext_stdout"

    # 9e. rdsi index (expected pass & fail)
    cli_idx="src/src_tests/bin/cli_idx.rdsi"
    cli_idx_bad="src/src_tests/bin/cli_idx_bad.rdsi"
    cli_idx_zran="src/src_tests/bin/cli_idx_zran.rdsi"
    rm -f "$cli_idx" "$cli_idx_bad" "$cli_idx_zran"
    check_cli_rc 0 "rdsi index -h exits 0" index -h
    check_cli_rc 1 "rdsi index -c exits 1 when .rdsi is missing" \
        index -q -c -o "$cli_idx" tests/test_data/test.rds
    check_cli_rc 0 "rdsi index builds and writes .rdsi" \
        index -q -o "$cli_idx" tests/test_data/test.rds
    check_cli_rc 0 "rdsi index -c exits 0 when .rdsi is fresh" \
        index -q -c -o "$cli_idx" tests/test_data/test.rds
    check_cli_stdout_rc 0 "Up to date: $cli_idx" "rdsi index skips rebuild when fresh" \
        index -o "$cli_idx" tests/test_data/test.rds
    check_cli_stdout_rc 0 "Wrote $cli_idx" "rdsi index -f forces rebuild" \
        index -f -o "$cli_idx" tests/test_data/test.rds
    check_cli_rc 0 "rdsi index -s builds custom zran_span .rdsi" \
        index -q -s 524288 -o "$cli_idx_zran" tests/test_data/zran_multi_gz.rds
    check_cli_rc 0 "rdsi paths reuses written .rdsi via -i" \
        paths -q -i "$cli_idx" -p '/s4' tests/test_data/test.rds
    check_cli_rc 1 "rdsi index -c rejects stale .rdsi (mismatched target file)" \
        index -q -c -o "$cli_idx" tests/test_data/grow_test.rds
    printf 'not a valid rdsi file' > "$cli_idx_bad"
    check_cli_rc 1 "rdsi index -c rejects corrupt .rdsi" \
        index -q -c -o "$cli_idx_bad" tests/test_data/test.rds
    check_cli_rc 2 "rdsi index rejects invalid -s value (rc=2)" \
        index -s badspan -o "$cli_idx" tests/test_data/test.rds
    check_cli_rc 1 "rdsi index rejects missing input file (rc=1)" \
        index -q -o "$cli_idx" tests/test_data/no_such_file.rds
    check_cli_rc 1 "rdsi index rejects corrupt input RDS (rc=1)" \
        index -q -o "$cli_idx" tests/test_data/corrupt/01_bad_header_mode.rds
    check_cli_rc 1 "rdsi index rejects unwritable output path (rc=1)" \
        index -q -o /nonexistent_dir_rdsi_test/out.rdsi tests/test_data/test.rds
    check_cli_rc 2 "rdsi index rejects missing file arg (rc=2)" index
    rm -f "$cli_idx" "$cli_idx_bad" "$cli_idx_zran"

    if [ "$cli_fail" -ne 0 ]; then
        record_fail "section 9: rdsi CLI" "$cli_fail"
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
