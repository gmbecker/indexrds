#!/usr/bin/env bash
set -euo pipefail

keep_outputs=0
compile_only=0
for arg in "$@"; do
    case "$arg" in
        --keep-outputs) keep_outputs=1 ;;
        --compile-only) compile_only=1 ;;
        -h|--help)
            echo "Usage: $0 [--keep-outputs] [--compile-only]"
            exit 0
            ;;
        *)
            echo "Unknown argument: $arg (expected --keep-outputs or --compile-only)" >&2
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

mkdir -p src/src_tests/bin

echo "=== Building core shared library via R CMD SHLIB ==="
rm -f src/indexrds.o src/rdsipath.o src/accessrds.o src/extractrds.o src/rdsi_files.o src/index_compressed.o "$SHLIB"
PKG_CFLAGS="$PKG_FLAGS" PKG_LIBS="-lz -fsanitize=undefined" \
    R CMD SHLIB -o "$SHLIB" src/indexrds.c src/rdsipath.c src/accessrds.c src/extractrds.c src/rdsi_files.c src/index_compressed.c

echo "=== Building test binaries ==="
cc $CFLAGS src/src_tests/indextest.c    $LINK_FLAGS -o src/src_tests/bin/indextest
cc $CFLAGS src/src_tests/validatetest.c $LINK_FLAGS -o src/src_tests/bin/validatetest
cc $CFLAGS src/src_tests/pathtest.c     $LINK_FLAGS -o src/src_tests/bin/pathtest
cc $CFLAGS src/src_tests/accesstest.c   $LINK_FLAGS -o src/src_tests/bin/accesstest
cc $CFLAGS src/src_tests/extracttest.c  $LINK_FLAGS -o src/src_tests/bin/extracttest
cc $CFLAGS src/src_tests/rdsifiletest.c $LINK_FLAGS -o src/src_tests/bin/rdsifiletest

if [ "$compile_only" -eq 1 ]; then
    OUT="src/src_tests/bin/rdsi_str" ./src/cli/build.sh
    echo "Compile-only check passed."
    if [ "$keep_outputs" -eq 0 ]; then
        rm -f src/indexrds.o src/rdsipath.o src/accessrds.o src/extractrds.o src/rdsi_files.o src/index_compressed.o
        rm -rf src/src_tests/bin
    fi
    exit 0
fi

echo ""
echo "=== 1. Valid RDS indexing tests (EOF, 0 errors, exact table contents) ==="
for rds in src/src_tests/data/test.rds src/src_tests/data/grow_test.rds src/src_tests/data/str_dedup_test.rds; do
    base="$(basename "$rds")"
    ./src/src_tests/bin/indextest "$rds" > "src/src_tests/bin/${base}.out"
    if diff -u "${rds}.expected" "src/src_tests/bin/${base}.out"; then
        echo "[PASS] $rds (exact EOF, 0 errors, golden table match)"
    else
        echo "[FAIL] $rds output differs from ${rds}.expected"
        exit 1
    fi
done
if ./src/src_tests/bin/indextest src/src_tests/data/lm_test.rds > /dev/null; then
    echo "[PASS] src/src_tests/data/lm_test.rds (exact EOF, 0 errors, non-LISTSXP CDR)"
else
    echo "[FAIL] src/src_tests/data/lm_test.rds indexing failed"
    exit 1
fi
if ./src/src_tests/bin/indextest src/src_tests/data/test.RData > /dev/null; then
    echo "[PASS] src/src_tests/data/test.RData (exact EOF, 0 errors, RData magic)"
else
    echo "[FAIL] src/src_tests/data/test.RData indexing failed"
    exit 1
fi
if ./src/src_tests/bin/indextest src/src_tests/data/test_v2.rds > /dev/null; then
    echo "[PASS] src/src_tests/data/test_v2.rds (exact EOF, 0 errors, format v2)"
else
    echo "[FAIL] src/src_tests/data/test_v2.rds indexing failed"
    exit 1
fi
if ./src/src_tests/bin/indextest src/src_tests/data/test_v2.RData > /dev/null; then
    echo "[PASS] src/src_tests/data/test_v2.RData (exact EOF, 0 errors, format v2 RData)"
else
    echo "[FAIL] src/src_tests/data/test_v2.RData indexing failed"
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

check_stream_reject() {
    local file="$1"
    local out
    set +e
    out="$(./src/src_tests/bin/indextest "$file" 2>&1)"
    local rc=$?
    set -e
    if [ "$rc" -ne 0 ] && printf '%s\n' "$out" | grep -q 'Failed to open stream'; then
        printf '[PASS] %-38s rejected by create_rdsi_stream/detect_seek_mode\n' "$file"
        corrupt_pass=$((corrupt_pass + 1))
    else
        printf '[FAIL] %-38s rc=%d (expected stream open rejection)\n' "$file" "$rc"
        corrupt_fail=$((corrupt_fail + 1))
    fi
}

check_corrupt src/src_tests/data/corrupt/01_bad_header_mode.rds    -4 0
check_corrupt src/src_tests/data/corrupt/02_bad_header_nl.rds      -3 0
check_stream_reject src/src_tests/data/corrupt/03_trunc_header.rds
check_corrupt src/src_tests/data/corrupt/04_unknown_sxp.rds        -4 31
check_corrupt src/src_tests/data/corrupt/05_neg_vec_len.rds        -3 55
check_corrupt src/src_tests/data/corrupt/06_trunc_mid_vec.rds      -1 59
check_corrupt src/src_tests/data/corrupt/07_bad_char_len.rds       -3 127
check_corrupt src/src_tests/data/corrupt/08_bad_ref_zero.rds       -3 35
check_corrupt src/src_tests/data/corrupt/09_trunc_attribs.rds      -1 847
check_corrupt src/src_tests/data/corrupt/10_bad_bc_nreps.rds       -3 663
check_corrupt src/src_tests/data/corrupt/11_bad_names_char_len.rds -3 829
check_corrupt src/src_tests/data/corrupt/12_trunc_header_14b.rds   -1 14
check_corrupt src/src_tests/data/corrupt/13_bad_rdata_magic.RData  -3 0
check_corrupt src/src_tests/data/corrupt/14_unsupported_v1.rds     -4 2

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

echo ""
echo "=== 6. End-to-end value extraction tests (extractrds + R readRDS) ==="
extract_pass=0
extract_fail=0
out_tmp="src/src_tests/bin/extracted_tmp.rds"

check_extract() {
    local rds_file="$1"
    local rdsi_path="$2"
    local r_expr="$3"
    local chunk_size="${4:-4096}"
    if ! ./src/src_tests/bin/extracttest "$rds_file" "$rdsi_path" "$out_tmp" "$chunk_size"; then
        printf '[FAIL] extract %-30s (chunk=%s) C extraction failed\n' "$rdsi_path" "$chunk_size"
        extract_fail=$((extract_fail + 1))
        return
    fi
    if Rscript --vanilla -e "orig <- readRDS('$rds_file'); got <- readRDS('$out_tmp'); exp <- $r_expr; stopifnot(identical(got, exp))" >/dev/null 2>&1; then
        printf '[PASS] extract %-30s (chunk=%-4s) identical to R\n' "$rdsi_path" "$chunk_size"
        extract_pass=$((extract_pass + 1))
    else
        printf '[FAIL] extract %-30s (chunk=%-4s) R value mismatch\n' "$rdsi_path" "$chunk_size"
        Rscript --vanilla -e "orig <- readRDS('$rds_file'); got <- readRDS('$out_tmp'); exp <- $r_expr; str(got); str(exp)"
        extract_fail=$((extract_fail + 1))
    fi
}

# test.rds — all basic & complex R types + attributes + chunk-size stress tests
check_extract src/src_tests/data/test.rds "/nil"             'orig$nil'                                4096
check_extract src/src_tests/data/test.rds "/lgl"             'orig$lgl'                                4096
check_extract src/src_tests/data/test.rds "/int"             'orig$int'                                1
check_extract src/src_tests/data/test.rds "/dbl"             'orig$dbl'                                3
check_extract src/src_tests/data/test.rds "/cplx"            'orig$cplx'                               7
check_extract src/src_tests/data/test.rds "/chr"             'orig$chr'                                5
check_extract src/src_tests/data/test.rds "/raw"             'orig$raw'                                4096
check_extract src/src_tests/data/test.rds "/alt"             'orig$alt'                                4096
check_extract src/src_tests/data/test.rds "/s3"              'orig$s3'                                 1
check_extract src/src_tests/data/test.rds "/s3/@class"       'attr(orig$s3, "class")'                  4096
check_extract src/src_tests/data/test.rds "/s4"              'orig$s4'                                 3
check_extract src/src_tests/data/test.rds "/s4/@a"           'attr(orig$s4, "a")'                      4096
check_extract src/src_tests/data/test.rds "/s4/@class"       'attr(orig$s4, "class")'                  7
check_extract src/src_tests/data/test.rds "/s4/@class/@package" 'attr(attr(orig$s4, "class"), "package")' 4096
check_extract src/src_tests/data/test.rds "/expr"            'orig$expr'                               4096
check_extract src/src_tests/data/test.rds "/ns"              'orig$ns'                                 4096
check_extract src/src_tests/data/test.rds "/prim"            'orig$prim'                               4096
check_extract src/src_tests/data/test.rds "/spec"            'orig$spec'                               4096

# env / fn / bc have fresh environment pointer addresses on readRDS, so compare contents/behavior
for env_case in "env" "fn" "bc"; do
    if ! ./src/src_tests/bin/extracttest src/src_tests/data/test.rds "/${env_case}" "$out_tmp" 7; then
        printf '[FAIL] extract %-30s (chunk=7   ) C extraction failed\n' "/${env_case}"
        extract_fail=$((extract_fail + 1))
        continue
    fi
    if [ "$env_case" = "env" ]; then
        r_check='orig <- readRDS("src/src_tests/data/test.rds")$env; got <- readRDS("'"$out_tmp"'"); stopifnot(is.environment(got), identical(as.list(got, all.names=TRUE), as.list(orig, all.names=TRUE)))'
    else
        r_check='orig <- readRDS("src/src_tests/data/test.rds")[["'"$env_case"'"]]; got <- readRDS("'"$out_tmp"'"); stopifnot(is.function(got), identical(formals(got), formals(orig)), identical(got(10), orig(10)))'
    fi
    if Rscript --vanilla -e "$r_check" >/dev/null 2>&1; then
        printf '[PASS] extract %-30s (chunk=7   ) verified in R\n' "/${env_case}"
        extract_pass=$((extract_pass + 1))
    else
        printf '[FAIL] extract %-30s (chunk=7   ) R verification failed\n' "/${env_case}"
        Rscript --vanilla -e "$r_check" || true
        extract_fail=$((extract_fail + 1))
    fi
done

# grow_test.rds — root, deep list, 36 attributes, 100th element
check_extract src/src_tests/data/grow_test.rds "/."                               'orig'                                              4096
check_extract src/src_tests/data/grow_test.rds "/element_name_001_pad"            'orig$element_name_001_pad'                           7
check_extract src/src_tests/data/grow_test.rds "/*[first]/second"                 'orig$element_name_001_pad$second'                    1
check_extract src/src_tests/data/grow_test.rds "/*[first]/@custom_attr_35"        'attr(orig$element_name_001_pad, "custom_attr_35")'   3
check_extract src/src_tests/data/grow_test.rds "/element_name_100_pad"            'orig$element_name_100_pad'                           4096

# lm_test.rds — real lm() object (exercises non-LISTSXP CDR in LISTSXP)
check_extract src/src_tests/data/lm_test.rds   "/coefficients"                    'orig$coefficients'                                   7
check_extract src/src_tests/data/lm_test.rds   "/call"                            'orig$call'                                           5
check_extract src/src_tests/data/lm_test.rds   "/rank"                            'orig$rank'                                           4096
check_extract src/src_tests/data/lm_test.rds   "/df.residual"                     'orig$df.residual'                                    4096

# str_dedup_test.rds — repeated STRSXP values, shared names, overlapping attrs, attr/name/value collision, hash grow
check_extract src/src_tests/data/str_dedup_test.rds "/rep_chr"                        'orig$rep_chr'                                        5
check_extract src/src_tests/data/str_dedup_test.rds "/branch_a/shared_a"              'orig$branch_a$shared_a'                              7
check_extract src/src_tests/data/str_dedup_test.rds "/branch_a/shared_a/@overlap_attr" 'attr(orig$branch_a$shared_a, "overlap_attr")'       4096
check_extract src/src_tests/data/str_dedup_test.rds "/branch_a/shared_a/@tag_collide" 'attr(orig$branch_a$shared_a, "tag_collide")'         4096
check_extract src/src_tests/data/str_dedup_test.rds "/branch_a/tag_collide"           'orig$branch_a$tag_collide'                           4096
check_extract src/src_tests/data/str_dedup_test.rds "/branch_b/shared_a"              'orig$branch_b$shared_a'                              4096
check_extract src/src_tests/data/str_dedup_test.rds "/branch_b/shared_b/@overlap_attr" 'attr(orig$branch_b$shared_b, "overlap_attr")'       7
check_extract src/src_tests/data/str_dedup_test.rds "/branch_b/overlap_attr"          'orig$branch_b$overlap_attr'                          4096
check_extract src/src_tests/data/str_dedup_test.rds "/grow_keys_dup/k25"              'orig$grow_keys_dup$k25'                              4096
check_extract src/src_tests/data/str_dedup_test.rds "/grow_keys_dup/k50"              'orig$grow_keys_dup$k50'                              4096

# gzip / zran compressed RDS extraction tests (auto-detected via 0x1f 0x8b magic)
check_extract src/src_tests/data/test_gz.rds       "/int"                             'orig$int'                                            7
check_extract src/src_tests/data/test_gz.rds       "/s4/@class/@package"              'attr(attr(orig$s4, "class"), "package")'             4096
check_extract src/src_tests/data/test_gz.rds       "/chr"                             'orig$chr'                                            5
check_extract src/src_tests/data/zran_multi_gz.rds "/head_val"                        'orig$head_val'                                       4096
check_extract src/src_tests/data/zran_multi_gz.rds "/mid_chr"                         'orig$mid_chr'                                        7
check_extract src/src_tests/data/zran_multi_gz.rds "/tail_val"                        'orig$tail_val'                                       4096
check_extract src/src_tests/data/zran_multi_gz.rds "/tail_val/@note"                  'attr(orig$tail_val, "note")'                         5

# BGZF compressed RDS extraction tests (auto-detected via BC subfield)
check_extract src/src_tests/data/test_bgzf.rds     "/int"                             'orig$int'                                            7
check_extract src/src_tests/data/test_bgzf.rds     "/s4/@class/@package"              'attr(attr(orig$s4, "class"), "package")'             4096
check_extract src/src_tests/data/test_bgzf.rds     "/chr"                             'orig$chr'                                            5
check_extract src/src_tests/data/multi_bgzf.rds    "/head_val"                        'orig$head_val'                                       4096
check_extract src/src_tests/data/multi_bgzf.rds    "/mid_chr"                         'orig$mid_chr'                                        7
check_extract src/src_tests/data/multi_bgzf.rds    "/tail_val"                        'orig$tail_val'                                       4096
check_extract src/src_tests/data/multi_bgzf.rds    "/tail_val/@note"                  'attr(orig$tail_val, "note")'                         5

# RData extraction -> standalone RDS readable by readRDS()
for rda_case in '/a|env$a' '/b|env$b' '/b/x|env$b$x'; do
    rda_path="${rda_case%%|*}"
    rda_expr="${rda_case#*|}"
    if ! ./src/src_tests/bin/extracttest src/src_tests/data/test.RData "$rda_path" "$out_tmp" 7; then
        printf '[FAIL] extract %-30s (RData) C extraction failed\n' "$rda_path"
        extract_fail=$((extract_fail + 1))
        continue
    fi
    if Rscript --vanilla -e "env <- new.env(parent=emptyenv()); load('src/src_tests/data/test.RData', envir=env); got <- readRDS('$out_tmp'); stopifnot(identical(got, $rda_expr))" >/dev/null 2>&1; then
        printf '[PASS] extract %-30s (RData) identical to load()\n' "$rda_path"
        extract_pass=$((extract_pass + 1))
    else
        printf '[FAIL] extract %-30s (RData) R value mismatch\n' "$rda_path"
        extract_fail=$((extract_fail + 1))
    fi
done

# Format v2 RDS & RData extraction
check_extract src/src_tests/data/test_v2.rds "/int"        'orig$int'        7
check_extract src/src_tests/data/test_v2.rds "/s3"         'orig$s3'         4096
check_extract src/src_tests/data/test_v2.rds "/nested/val" 'orig$nested$val' 4096

for rda_case in '/x|env$x' '/y/msg|env$y$msg'; do
    rda_path="${rda_case%%|*}"
    rda_expr="${rda_case#*|}"
    if ! ./src/src_tests/bin/extracttest src/src_tests/data/test_v2.RData "$rda_path" "$out_tmp" 7; then
        printf '[FAIL] extract %-30s (v2 RData) C extraction failed\n' "$rda_path"
        extract_fail=$((extract_fail + 1))
        continue
    fi
    if Rscript --vanilla -e "env <- new.env(parent=emptyenv()); load('src/src_tests/data/test_v2.RData', envir=env); got <- readRDS('$out_tmp'); stopifnot(identical(got, $rda_expr))" >/dev/null 2>&1; then
        printf '[PASS] extract %-30s (v2 RData) identical to load()\n' "$rda_path"
        extract_pass=$((extract_pass + 1))
    else
        printf '[FAIL] extract %-30s (v2 RData) R value mismatch\n' "$rda_path"
        extract_fail=$((extract_fail + 1))
    fi
done

rm -f "$out_tmp"
echo "Extract summary: $extract_pass passed, $extract_fail failed"

echo ""
echo "=== 7. str_lite_index golden output, truncation & staleness tests ==="
check_str_golden() {
    local rds="$1"
    local depth="$2"
    local kids="$3"
    local expected="$4"
    local label="$5"
    local out_file="src/src_tests/bin/str_golden.out"
    ./src/src_tests/bin/extracttest --str-dump "$rds" "$depth" "$kids" > "$out_file"
    if diff -u "$expected" "$out_file"; then
        printf '[PASS] str_lite_index golden %-34s (%s)\n' "$label" "$expected"
    else
        printf '[FAIL] str_lite_index golden %-34s differs from %s\n' "$label" "$expected"
        rm -f "$out_file"
        exit 1
    fi
    rm -f "$out_file"
}

check_str_golden src/src_tests/data/test.rds      10 0 src/src_tests/data/str_test_rds.expected   "test.rds all SXPs (d=10,k=0)"
check_str_golden src/src_tests/data/grow_test.rds  0 4 src/src_tests/data/str_grow_d0_k4.expected "grow_test.rds root trunc (d=0,k=4)"
check_str_golden src/src_tests/data/grow_test.rds  1 1 src/src_tests/data/str_grow_d1_k1.expected "grow_test.rds 1 head/0 tail (k=1)"
check_str_golden src/src_tests/data/grow_test.rds  1 4 src/src_tests/data/str_grow_d1_k4.expected "grow_test.rds even trunc (k=4)"
check_str_golden src/src_tests/data/grow_test.rds  1 5 src/src_tests/data/str_grow_d1_k5.expected "grow_test.rds odd trunc (k=5)"
check_str_golden src/src_tests/data/grow_test.rds  1 0 src/src_tests/data/str_grow_d1_k0.expected "grow_test.rds unlimited (k=0)"

./src/src_tests/bin/extracttest --str-tests src/src_tests/data/grow_test.rds

echo ""
echo "=== 8. .rdsi file persistence round-trip & corruption tests ==="
./src/src_tests/bin/rdsifiletest

echo ""
echo "=== 9. Standalone rdsi_str CLI tests ==="
cli_fail=0
OUT="src/src_tests/bin/rdsi_str" ./src/cli/build.sh
cli_out="src/src_tests/bin/rdsi_str.out"
if ./src/src_tests/bin/rdsi_str -d 10 -k 0 src/src_tests/data/test.rds > "$cli_out" && \
   diff -u src/src_tests/data/str_test_rds.expected "$cli_out"; then
    printf '[PASS] rdsi_str test.rds matches str_test_rds.expected\n'
else
    printf '[FAIL] rdsi_str test.rds output mismatch or non-zero exit\n'
    cli_fail=$((cli_fail + 1))
fi
rm -f "$cli_out"

if ./src/src_tests/bin/rdsi_str -d 1 -p '/*[@class]' src/src_tests/data/test.rds > "$cli_out" && \
   diff -u src/src_tests/data/str_test_wildcard.expected "$cli_out"; then
    printf '[PASS] rdsi_str wildcard -p /*[@class] matches str_test_wildcard.expected\n'
else
    printf '[FAIL] rdsi_str wildcard -p /*[@class] output mismatch or non-zero exit\n'
    cli_fail=$((cli_fail + 1))
fi
rm -f "$cli_out"

if ./src/src_tests/bin/rdsi_str src/src_tests/data/corrupt/01_bad_header_mode.rds > /dev/null 2>&1; then
    printf '[FAIL] rdsi_str corrupt RDS unexpectedly exited 0\n'
    cli_fail=$((cli_fail + 1))
else
    printf '[PASS] rdsi_str rejects corrupt RDS with non-zero exit\n'
fi

if [ "$corrupt_fail" -ne 0 ] || [ "$extract_fail" -ne 0 ] || [ "$cli_fail" -ne 0 ]; then
    exit 1
fi

if [ "$keep_outputs" -eq 0 ]; then
    rm -f src/indexrds.o src/rdsipath.o src/accessrds.o src/extractrds.o src/rdsi_files.o src/index_compressed.o
    rm -rf src/src_tests/bin
fi
