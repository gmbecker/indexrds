#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../indexrds.h"
#include "tsv_reader.h"

static uint64_t plan_total_bytes(const rdsi_redirect_plan_t *plan) {
    uint64_t total = 0;
    for (uint32_t i = 0; i < plan->blocks.n_used; i++) {
        total += plan->redir_blocks[i].nbytes;
    }
    return total;
}

static int verify_indexed_rds(const char *path) {
    rdsi_input_t *out_stream = create_rdsi_stream(path, raw, 0);
    if (!out_stream) {
        fprintf(stderr, "Failed to reopen extracted file %s\n", path);
        return 1;
    }
    rdsi_index_t *out_index = build_rdsi_index(out_stream);
    if (!out_index) {
        fprintf(stderr, "build_rdsi_index returned NULL on %s\n", path);
        free_rdsi_input(out_stream);
        return 1;
    }
    offset end_pos = out_stream->position(out_stream);
    int bad = 0;
    if (out_index->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Extracted RDS %s failed indexing: code=%d off=%" PRIu64 " msg=%s\n",
                path, (int)out_index->first_error.err_code,
                out_index->first_error.fail_voffset, out_index->first_error.msg);
        bad = 1;
    } else if (end_pos != out_index->header.target_size) {
        fprintf(stderr, "Extracted RDS %s did not reach exact EOF: pos=%" PRIu64 " size=%" PRIu64 "\n",
                path, end_pos, out_index->header.target_size);
        bad = 1;
    }
    free_rdsi_index(out_index);
    free_rdsi_input(out_stream);
    return bad;
}

static int verify_chunked_matches_file(rdsi_extractor_t *ext, const char *file_path,
                                       size_t chunk_size) {
    uint64_t expected_bytes = plan_total_bytes(ext->plan);
    uint8_t *buf = malloc(chunk_size);
    uint8_t *file_buf = malloc(chunk_size);
    if (!buf || !file_buf) {
        fprintf(stderr, "OOM allocating chunk buffer\n");
        free(buf);
        free(file_buf);
        return 1;
    }

    FILE *fp = fopen(file_path, "rb");
    if (!fp) {
        fprintf(stderr, "Failed to open %s for chunk comparison\n", file_path);
        free(buf);
        free(file_buf);
        return 1;
    }

    uint64_t seen = 0;
    while (seen < expected_bytes) {
        uint64_t rem = expected_bytes - seen;
        size_t req = (rem < (uint64_t)chunk_size) ? (size_t)rem : chunk_size;
        size_t got = 0;
        rdsi_return_t rc = rdsi_read_redir_stream(ext, buf, req, &got);
        if (rc != RDSI_SUCCESS || got != req) {
            fprintf(stderr, "rdsi_read_redir_stream failed at %" PRIu64 "/%" PRIu64
                    " (req=%zu, got=%zu, rc=%d)\n",
                    seen, expected_bytes, req, got, (int)rc);
            fclose(fp);
            free(buf);
            free(file_buf);
            return 1;
        }
        if (fread(file_buf, 1, got, fp) != got || memcmp(buf, file_buf, got) != 0) {
            fprintf(stderr, "Chunked read (chunk=%zu) diverged from rdsi_write_subobj_file at %" PRIu64 "\n",
                    chunk_size, seen);
            fclose(fp);
            free(buf);
            free(file_buf);
            return 1;
        }
        seen += got;
    }

    // Verify reading 1 byte past EOF fails cleanly with n_read == 0
    uint8_t extra = 0;
    size_t extra_got = 99;
    rdsi_return_t rc = rdsi_read_redir_stream(ext, &extra, 1, &extra_got);
    if (rc != RDSI_READ_ERR || extra_got != 0) {
        fprintf(stderr, "Expected RDSI_READ_ERR (got=0) past end of plan, got rc=%d got=%zu\n",
                (int)rc, extra_got);
        fclose(fp);
        free(buf);
        free(file_buf);
        return 1;
    }

    fclose(fp);
    free(buf);
    free(file_buf);
    return 0;
}

static char *capture_str_lite(rdsi_index_t *index, uint32_t elt_idx,
                              uint32_t max_depth, uint32_t max_kids) {
    rdsi_string_pool_t out_buf = {0};
    if (str_lite_index(index, elt_idx, max_depth, max_kids, &out_buf) != RDSI_SUCCESS) {
        rdsi_pool_free(&out_buf);
        return NULL;
    }
    offset off;
    if (rdsi_pool_append(&out_buf, "", 1, &off) != RDSI_SUCCESS) {
        rdsi_pool_free(&out_buf);
        return NULL;
    }
    return (char *)out_buf.pool;
}

static size_t count_substr(const char *haystack, const char *needle) {
    size_t count = 0;
    size_t nlen = strlen(needle);
    const char *p = haystack;
    while ((p = strstr(p, needle)) != NULL) {
        count++;
        p += nlen;
    }
    return count;
}

static int run_str_lite_tests(const char *grow_rds_path) {
    rdsi_input_t *stream = create_rdsi_stream(grow_rds_path, raw, 0);
    if (!stream) {
        fprintf(stderr, "Failed to open %s\n", grow_rds_path);
        return 1;
    }
    rdsi_index_t *index = build_rdsi_index(stream);
    if (!index || index->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index %s\n", grow_rds_path);
        free_rdsi_index(index);
        free_rdsi_input(stream);
        return 1;
    }

    int fail = 0;

    // 1. Unlimited children (max_kids = 0): must print all 100 children, no truncation marker
    char *out_all = capture_str_lite(index, 0, 1, 0);
    if (!out_all ||
        count_substr(out_all, "$ element_name_") != 100 ||
        strstr(out_all, "$ element_name_001_pad") == NULL ||
        strstr(out_all, "$ element_name_050_pad") == NULL ||
        strstr(out_all, "$ element_name_100_pad") == NULL ||
        strstr(out_all, "more children") != NULL) {
        fprintf(stderr, "[FAIL] str_lite_index max_kids=0 (unlimited)\n");
        fail++;
    } else {
        printf("[PASS] str_lite_index max_kids=0   (all 100 children printed, no truncation)\n");
    }
    free(out_all);

    // 2. max_kids = 1: 1 head child, 0 tail children, "<... 99 more children ...>"
    char *out_one = capture_str_lite(index, 0, 1, 1);
    if (!out_one ||
        count_substr(out_one, "$ element_name_") != 1 ||
        strstr(out_one, "$ element_name_001_pad") == NULL ||
        strstr(out_one, "$ element_name_002_pad") != NULL ||
        strstr(out_one, "$ element_name_100_pad") != NULL ||
        strstr(out_one, "<... 99 more children ...>") == NULL) {
        fprintf(stderr, "[FAIL] str_lite_index max_kids=1\n");
        fail++;
    } else {
        printf("[PASS] str_lite_index max_kids=1   (1 head, 0 tail, <... 99 more children ...>)\n");
    }
    free(out_one);

    // 3. max_kids = 4: 2 head, 2 tail, "<... 96 more children ...>", and depth <truncated>
    char *out_four = capture_str_lite(index, 0, 1, 4);
    if (!out_four ||
        count_substr(out_four, "$ element_name_") != 4 ||
        strstr(out_four, "$ element_name_001_pad") == NULL ||
        strstr(out_four, "$ element_name_002_pad") == NULL ||
        strstr(out_four, "$ element_name_003_pad") != NULL ||
        strstr(out_four, "$ element_name_099_pad") == NULL ||
        strstr(out_four, "$ element_name_100_pad") == NULL ||
        strstr(out_four, "<... 96 more children ...>") == NULL ||
        strstr(out_four, ".. <truncated>") == NULL) {
        fprintf(stderr, "[FAIL] str_lite_index max_kids=4\n");
        fail++;
    } else {
        printf("[PASS] str_lite_index max_kids=4   (2 head, 2 tail, <... 96 more children ...>)\n");
    }
    free(out_four);

    // 4. max_kids = 5 (odd): 3 head, 2 tail, "<... 95 more children ...>"
    char *out_five = capture_str_lite(index, 0, 1, 5);
    if (!out_five ||
        count_substr(out_five, "$ element_name_") != 5 ||
        strstr(out_five, "$ element_name_003_pad") == NULL ||
        strstr(out_five, "$ element_name_004_pad") != NULL ||
        strstr(out_five, "$ element_name_098_pad") != NULL ||
        strstr(out_five, "$ element_name_099_pad") == NULL ||
        strstr(out_five, "<... 95 more children ...>") == NULL) {
        fprintf(stderr, "[FAIL] str_lite_index max_kids=5\n");
        fail++;
    } else {
        printf("[PASS] str_lite_index max_kids=5   (3 head, 2 tail, <... 95 more children ...>)\n");
    }
    free(out_five);

    // 5. max_kids = 100 (exact boundary) & max_kids = 200 (> n_kids): must match max_kids=0 byte-for-byte
    char *out_unlim = capture_str_lite(index, 0, 1, 0);
    for (uint32_t k = 100; k <= 200; k += 100) {
        char *out_big = capture_str_lite(index, 0, 1, k);
        if (!out_big || !out_unlim ||
            strcmp(out_big, out_unlim) != 0) {
            fprintf(stderr, "[FAIL] str_lite_index max_kids=%u differs from max_kids=0\n", k);
            fail++;
        } else {
            printf("[PASS] str_lite_index max_kids=%-3u (byte-identical to max_kids=0, no truncation)\n", k);
        }
        free(out_big);
    }
    free(out_unlim);

    // 6. mtime-only drift with matching CRC32 stays fresh (portable across cp/download);
    //    mtime + fingerprint mismatch triggers RDSI_STALE_FPRINT.
    int64_t orig_mtime = index->header.target_mtime;
    uint32_t orig_crc = index->header.target_crc;
    index->header.target_mtime += 1;
    rdsi_return_t cp_rc = rdsi_index_freshness(index);
    if (cp_rc != RDSI_SUCCESS) {
        fprintf(stderr, "[FAIL] mtime drift with matching CRC expected RDSI_SUCCESS, got %d\n", (int)cp_rc);
        fail++;
    } else {
        printf("[PASS] mtime drift + matching CRC  (still fresh, portable across cp)\n");
    }

    index->header.target_crc ^= 1u;
    char *out_stale_fprint = capture_str_lite(index, 0, 1, 4);
    if (!out_stale_fprint ||
        strstr(out_stale_fprint, "RDSI for ") == NULL ||
        strstr(out_stale_fprint, "[STALE INDEX (file fingerprint mismatch) - contents omitted]") == NULL ||
        count_substr(out_stale_fprint, "\n") != 2 ||
        count_substr(out_stale_fprint, "$ element_name_") != 0) {
        fprintf(stderr, "[FAIL] str_lite_index stale fprint check\n");
        fail++;
    } else {
        printf("[PASS] str_lite_index stale fprint (2 lines, fingerprint reason, omits tree)\n");
    }
    free(out_stale_fprint);

    rdsi_extractor_t stale_ext = {0};
    rdsi_return_t stale_rc = init_extractor(index, stream, 0, &stale_ext);
    if (stale_rc != RDSI_STALE_FPRINT) {
        fprintf(stderr, "[FAIL] init_extractor stale fprint expected RDSI_STALE_FPRINT (%d), got %d\n",
                (int)RDSI_STALE_FPRINT, (int)stale_rc);
        fail++;
    } else {
        printf("[PASS] init_extractor stale fprint (hard error RDSI_STALE_FPRINT=%d)\n", (int)stale_rc);
    }
    index->header.target_mtime = orig_mtime;
    index->header.target_crc = orig_crc;

    // 7. Stale index (size): str_lite_index omits tree with size reason; init_extractor returns RDSI_STALE_SIZE
    index->header.target_size += 1;
    char *out_stale_size = capture_str_lite(index, 0, 1, 4);
    if (!out_stale_size ||
        strstr(out_stale_size, "RDSI for ") == NULL ||
        strstr(out_stale_size, "[STALE INDEX (file size mismatch) - contents omitted]") == NULL ||
        count_substr(out_stale_size, "\n") != 2 ||
        count_substr(out_stale_size, "$ element_name_") != 0) {
        fprintf(stderr, "[FAIL] str_lite_index stale size check\n");
        fail++;
    } else {
        printf("[PASS] str_lite_index stale size   (2 lines, size reason, omits tree)\n");
    }
    free(out_stale_size);

    stale_rc = init_extractor(index, stream, 0, &stale_ext);
    if (stale_rc != RDSI_STALE_SIZE) {
        fprintf(stderr, "[FAIL] init_extractor stale size expected RDSI_STALE_SIZE (%d), got %d\n",
                (int)RDSI_STALE_SIZE, (int)stale_rc);
        fail++;
    } else {
        printf("[PASS] init_extractor stale size   (hard error RDSI_STALE_SIZE=%d)\n", (int)stale_rc);
    }
    free_extractor(&stale_ext);

    free_rdsi_index(index);
    free_rdsi_input(stream);
    return fail ? 1 : 0;
}

static int check_dup_case(rdsi_index_t *index, uint32_t elt_idx,
                          uint32_t exp_dup_pos, const char *exp_path_label,
                          const char *exp_tree_label, const char *roundtrip_path,
                          const char *label) {
    uint32_t got_dup = 999;
    rdsi_lookup_elt_name(index, elt_idx, &got_dup);
    char path_buf[128] = {0};
    char tree_buf[128] = {0};
    int plen = format_elt_label(index, elt_idx, true, path_buf, sizeof(path_buf));
    int tlen = format_elt_label(index, elt_idx, false, tree_buf, sizeof(tree_buf));

    int bad = 0;
    if (got_dup != exp_dup_pos) {
        printf("[FAIL] dup_name %-28s dup_pos=%u (expected %u)\n", label, got_dup, exp_dup_pos);
        bad = 1;
    }
    if (plen < 0 || strcmp(path_buf, exp_path_label) != 0) {
        printf("[FAIL] dup_name %-28s path_label='%s' (expected '%s')\n", label, path_buf, exp_path_label);
        bad = 1;
    }
    if (tlen < 0 || strcmp(tree_buf, exp_tree_label) != 0) {
        printf("[FAIL] dup_name %-28s tree_label='%s' (expected '%s')\n", label, tree_buf, exp_tree_label);
        bad = 1;
    }
    if (roundtrip_path) {
        rdsi_matchset_t ms = {0};
        rdsi_return_t rc = apply_rdsipath(index, roundtrip_path, &ms);
        if (rc != RDSI_SUCCESS || ms.elts.n_used != 1 || ms.elt_idxs[0] != elt_idx) {
            printf("[FAIL] dup_name %-28s roundtrip '%s' rc=%d n=%u got=%u (expected elt=%u)\n",
                   label, roundtrip_path, (int)rc, ms.elts.n_used,
                   ms.elts.n_used > 0 ? ms.elt_idxs[0] : RDSI_NO_IDX, elt_idx);
            bad = 1;
        }
        free(ms.elt_idxs);
    }
    if (!bad) {
        printf("[PASS] dup_name %-28s (dup=%u, path='%s', tree='%s')\n",
               label, got_dup, path_buf, tree_buf);
    }
    return bad;
}

static int run_dup_name_tests(const char *rds_path) {
    rdsi_input_t *stream = create_rdsi_stream(rds_path, raw, 0);
    if (!stream) {
        fprintf(stderr, "Failed to open %s\n", rds_path);
        return 1;
    }
    rdsi_index_t *index = build_rdsi_index(stream);
    if (!index || index->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index %s\n", rds_path);
        free_rdsi_index(index);
        free_rdsi_input(stream);
        return 1;
    }

    int fail = 0;
    rdsi_elt_row_t root = index->elt_table.elt_table[0];
    if (root.n_kids != 11 || root.first_names_idx == RDSI_NO_IDX) {
        printf("[FAIL] dup_name root structure n_kids=%u first_names_idx=%u\n",
               root.n_kids, root.first_names_idx);
        free_rdsi_index(index);
        free_rdsi_input(stream);
        return 1;
    }

    // 1. Check raw dup_name_pos across all 11 top-level names ("" and NA are unnamed -> 0)
    const uint32_t exp_top_dups[11] = {1, 0, 2, 3, 1, 2, 0, 0, 0, 0, 0};
    int raw_bad = 0;
    for (uint32_t i = 0; i < 11; i++) {
        uint32_t got = index->name_table.name_table[root.first_names_idx + i].dup_name_pos;
        if (got != exp_top_dups[i]) {
            printf("[FAIL] dup_name top_raw[%u] dup_name_pos=%u (expected %u)\n",
                   i, got, exp_top_dups[i]);
            raw_bad = 1;
            fail++;
        }
    }
    if (!raw_bad) {
        printf("[PASS] dup_name %-28s (11 top-level rows incl. \"\" dups & NA)\n", "top_raw[0..10]");
    }

    // 2. Plain duplicates, unique, and quoted duplicates + round-trip
    fail += check_dup_case(index, root.first_elt_idx + 0, 1, "/a[1]", "$ a", "/a[1]", "plain dup #1");
    fail += check_dup_case(index, root.first_elt_idx + 1, 0, "/b", "$ b", "/b", "plain unique");
    fail += check_dup_case(index, root.first_elt_idx + 2, 2, "/a[2]", "$ a", "/a[2]", "plain dup #2");
    fail += check_dup_case(index, root.first_elt_idx + 3, 3, "/a[3]", "$ a", "/a[3]", "plain dup #3");
    fail += check_dup_case(index, root.first_elt_idx + 4, 1, "/\"a b\"[1]", "$ \"a b\"", "/\"a b\"[1]", "quoted dup #1");
    fail += check_dup_case(index, root.first_elt_idx + 5, 2, "/\"a b\"[2]", "$ \"a b\"", "/\"a b\"[2]", "quoted dup #2");

    // 3. Nested container scoping: sub/a must be unique (dup_name_pos == 0)
    rdsi_elt_row_t sub = index->elt_table.elt_table[root.first_elt_idx + 6];
    fail += check_dup_case(index, sub.first_elt_idx + 0, 0, "/a", "$ a", "/sub/a", "nested unique a");

    // 4. Larger container (40 kids, exercises hash table growth)
    rdsi_elt_row_t big = index->elt_table.elt_table[root.first_elt_idx + 10];
    int big_bad = 0;
    for (uint32_t i = 0; i < big.n_kids; i++) {
        uint32_t exp = 0;
        if (i == 1) exp = 1;
        else if (i == 16) exp = 2;
        else if (i == 38) exp = 3;
        else if (i == 4) exp = 1;
        else if (i == 24) exp = 2;
        uint32_t got = index->name_table.name_table[big.first_names_idx + i].dup_name_pos;
        if (got != exp) {
            printf("[FAIL] dup_name big[%u] dup_name_pos=%u (expected %u)\n", i, got, exp);
            big_bad = 1;
            fail++;
        }
    }
    if (!big_bad) {
        printf("[PASS] dup_name %-28s (40-kid container hash growth)\n", "big[0..39]");
    }
    fail += check_dup_case(index, big.first_elt_idx + 16, 2, "/dup_big[2]", "$ dup_big",
                           "/big/dup_big[2]", "big dup_big #2");
    fail += check_dup_case(index, big.first_elt_idx + 24, 2, "/other_dup[2]", "$ other_dup",
                           "/big/other_dup[2]", "big other_dup #2");

    // 5. Unquotable attribute name (contains both ' and ") falls back to /@*[pos] and round-trips
    rdsi_elt_row_t b_row = index->elt_table.elt_table[root.first_elt_idx + 1];
    if (b_row.n_attrib != 2 || b_row.first_attr_elt_idx == RDSI_NO_IDX) {
        printf("[FAIL] dup_name unquotable_attr setup n_attrib=%u\n", b_row.n_attrib);
        fail++;
    } else {
        uint32_t weird_attr_idx = b_row.first_attr_elt_idx + 1;
        char path_buf[128] = {0};
        char tree_buf[128] = {0};
        int plen = format_elt_label(index, weird_attr_idx, true, path_buf, sizeof(path_buf));
        int tlen = format_elt_label(index, weird_attr_idx, false, tree_buf, sizeof(tree_buf));
        int attr_bad = 0;
        if (plen < 0 || strcmp(path_buf, "/@*[2]") != 0) {
            printf("[FAIL] dup_name unquotable_attr path_label='%s' (expected '/@*[2]')\n", path_buf);
            attr_bad = 1;
        }
        if (tlen < 0 || strcmp(tree_buf, "- @a'b\"c") != 0) {
            printf("[FAIL] dup_name unquotable_attr tree_label='%s' (expected '- @a'b\"c')\n", tree_buf);
            attr_bad = 1;
        }
        rdsi_matchset_t ms = {0};
        rdsi_return_t rc = apply_rdsipath(index, "/b/@*[2]", &ms);
        if (rc != RDSI_SUCCESS || ms.elts.n_used != 1 || ms.elt_idxs[0] != weird_attr_idx) {
            printf("[FAIL] dup_name unquotable_attr roundtrip '/b/@*[2]' rc=%d n=%u got=%u (expected %u)\n",
                   (int)rc, ms.elts.n_used, ms.elts.n_used > 0 ? ms.elt_idxs[0] : RDSI_NO_IDX, weird_attr_idx);
            attr_bad = 1;
        }
        free(ms.elt_idxs);
        if (!attr_bad) {
            printf("[PASS] dup_name %-28s (path='%s', tree='%s', roundtrip '/b/@*[2]')\n",
                   "unquotable_attr", path_buf, tree_buf);
        } else {
            fail++;
        }
    }

    free_rdsi_index(index);
    free_rdsi_input(stream);
    return fail ? 1 : 0;
}

static int run_str_dump(const char *rds_path, uint32_t max_depth, uint32_t max_kids) {
    rdsi_input_t *stream = create_rdsi_stream(rds_path, raw, 0);
    if (!stream) {
        fprintf(stderr, "Failed to open %s\n", rds_path);
        return 1;
    }
    rdsi_index_t *index = build_rdsi_index(stream);
    if (!index || index->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index %s\n", rds_path);
        free_rdsi_index(index);
        free_rdsi_input(stream);
        return 1;
    }
    rdsi_string_pool_t out_buf = {0};
    rdsi_return_t rc = str_lite_index(index, 0, max_depth, max_kids, &out_buf);
    if (rc == RDSI_SUCCESS && out_buf.pool_nbytes > 0) {
        fwrite(out_buf.pool, 1, (size_t)out_buf.pool_nbytes, stdout);
    }
    rdsi_pool_free(&out_buf);
    free_rdsi_index(index);
    free_rdsi_input(stream);
    return (rc == RDSI_SUCCESS) ? 0 : 1;
}

static int run_chunk_tests(const char *tsv_path, const char *out_path) {
    FILE *fp = fopen(tsv_path, "r");
    if (!fp) {
        fprintf(stderr, "Failed to open %s\n", tsv_path);
        return 1;
    }

    static const size_t small_chunks[] = {1, 3, 5, 7, 4096};
    int passed = 0, failed = 0, case_idx = 0;
    char cur_fx[256] = "";
    rdsi_input_t *stream = NULL;
    rdsi_index_t *index = NULL;

    char line[4096];
    char *cols[16];
    int ncols;
    tsv_skip_header(fp, line, sizeof(line));

    while ((ncols = tsv_next_row(fp, line, sizeof(line), cols, 16)) > 0) {
        if (ncols < 10 || strcmp(cols[5], "-") == 0 || strcmp(cols[8], "-") == 0) {
            continue;
        }
        const char *fx = cols[5];
        const char *path_str = cols[1];

        if (strcmp(fx, cur_fx) != 0) {
            free_rdsi_index(index);
            free_rdsi_input(stream);
            index = NULL;
            stream = NULL;
            char full_path[512];
            snprintf(full_path, sizeof(full_path), "tests/test_data/%s", fx);
            stream = create_rdsi_stream(full_path, raw, 0);
            if (!stream) {
                printf("[FAIL] extract %-32s open failed (%s)\n", path_str, full_path);
                failed++;
                continue;
            }
            index = build_rdsi_index(stream);
            if (!index || index->first_error.err_code != RDSI_SUCCESS) {
                printf("[FAIL] extract %-32s index failed (%s)\n", path_str, full_path);
                failed++;
                continue;
            }
            snprintf(cur_fx, sizeof(cur_fx), "%s", fx);
        }

        rdsi_matchset_t ms = {0};
        rdsi_return_t rc = apply_rdsipath(index, path_str, &ms);
        if (rc != RDSI_SUCCESS || ms.elts.n_used != 1) {
            printf("[FAIL] extract %-32s apply_rdsipath rc=%d n=%" PRIu32 "\n",
                   path_str, (int)rc, ms.elts.n_used);
            free(ms.elt_idxs);
            failed++;
            continue;
        }

        uint32_t elt_idx = ms.elt_idxs[0];
        rdsi_elt_row_t row = index->elt_table.elt_table[elt_idx];
        uint64_t approx_sz = row.body_end_voffset - row.start_voffset;
        size_t chunk_sz = (approx_sz > 65536)
                              ? 4096
                              : small_chunks[case_idx % (int)(sizeof(small_chunks) / sizeof(small_chunks[0]))];
        case_idx++;

        rdsi_extractor_t ext = {0};
        int bad = 0;
        rc = init_extractor(index, stream, elt_idx, &ext);
        if (rc != RDSI_SUCCESS) bad = 1;
        if (!bad && rdsi_write_subobj_file(&ext, out_path) != RDSI_SUCCESS) bad = 1;
        if (!bad) bad = verify_indexed_rds(out_path);
        if (!bad) {
            rc = init_extractor(index, stream, elt_idx, &ext);
            if (rc != RDSI_SUCCESS) bad = 1;
            else bad = verify_chunked_matches_file(&ext, out_path, chunk_sz);
        }
        free_extractor(&ext);
        free(ms.elt_idxs);

        if (!bad) {
            printf("[PASS] extract %-18s %-30s (chunk=%zu)\n", fx, path_str, chunk_sz);
            passed++;
        } else {
            printf("[FAIL] extract %-18s %-30s (chunk=%zu)\n", fx, path_str, chunk_sz);
            failed++;
        }
    }

    fclose(fp);
    remove(out_path);
    free_rdsi_index(index);
    free_rdsi_input(stream);
    if (passed + failed == 0) {
        printf("[FAIL] no extraction cases loaded from %s\n", tsv_path);
        return 1;
    }
    printf("Extract chunk summary: %d passed, %d failed (total %d)\n",
           passed, failed, passed + failed);
    return failed ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc == 4 && strcmp(argv[1], "--chunk-tests") == 0) {
        return run_chunk_tests(argv[2], argv[3]);
    }
    if (argc == 3 && strcmp(argv[1], "--str-tests") == 0) {
        return run_str_lite_tests(argv[2]);
    }
    if (argc == 3 && strcmp(argv[1], "--dup-name-tests") == 0) {
        return run_dup_name_tests(argv[2]);
    }
    if (argc == 5 && strcmp(argv[1], "--str-dump") == 0) {
        uint32_t max_depth = (uint32_t)strtoul(argv[3], NULL, 10);
        uint32_t max_kids = (uint32_t)strtoul(argv[4], NULL, 10);
        return run_str_dump(argv[2], max_depth, max_kids);
    }
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <rds_file> <rdsipath> <out_rds_file> [chunk_size]\n", argv[0]);
        return 2;
    }
    const char *rds_path = argv[1];
    const char *path_str = argv[2];
    const char *out_path = argv[3];
    size_t chunk_size = (argc >= 5) ? (size_t)strtoull(argv[4], NULL, 10) : 4096;
    if (chunk_size == 0) chunk_size = 1;

    rdsi_input_t *stream = create_rdsi_stream(rds_path, raw, 0);
    if (!stream) {
        fprintf(stderr, "Failed to open %s\n", rds_path);
        return 1;
    }
    rdsi_index_t *index = build_rdsi_index(stream);
    if (!index || index->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index %s\n", rds_path);
        free_rdsi_index(index);
        free_rdsi_input(stream);
        return 1;
    }

    rdsi_matchset_t ms = {0};
    rdsi_return_t rc = apply_rdsipath(index, path_str, &ms);
    if (rc != RDSI_SUCCESS || ms.elts.n_used != 1) {
        fprintf(stderr, "apply_rdsipath(\"%s\") returned rc=%d n_elts=%" PRIu32 " (expected 1)\n",
                path_str, (int)rc, ms.elts.n_used);
        free(ms.elt_idxs);
        free_rdsi_index(index);
        free_rdsi_input(stream);
        return 1;
    }

    rdsi_extractor_t ext = {0};
    int bad = 0;

    // Pass 1: write subobject via rdsi_write_subobj_file and verify valid RDS + exact EOF
    rc = init_extractor(index, stream, ms.elt_idxs[0], &ext);
    if (rc != RDSI_SUCCESS) {
        fprintf(stderr, "init_extractor failed for elt %" PRIu32 ": rc=%d\n", ms.elt_idxs[0], (int)rc);
        bad = 1;
    }
    if (!bad) {
        rc = rdsi_write_subobj_file(&ext, out_path);
        if (rc != RDSI_SUCCESS) {
            fprintf(stderr, "rdsi_write_subobj_file(%s) failed: rc=%d\n", out_path, (int)rc);
            bad = 1;
        }
    }
    if (!bad) {
        bad = verify_indexed_rds(out_path);
    }

    // Pass 2: reuse extractor and verify arbitrary chunk_size streaming matches byte-for-byte
    if (!bad) {
        rc = init_extractor(index, stream, ms.elt_idxs[0], &ext);
        if (rc != RDSI_SUCCESS) {
            fprintf(stderr, "re-init_extractor failed: rc=%d\n", (int)rc);
            bad = 1;
        } else {
            bad = verify_chunked_matches_file(&ext, out_path, chunk_size);
        }
    }

    free_extractor(&ext);
    free(ms.elt_idxs);
    free_rdsi_index(index);
    free_rdsi_input(stream);
    return bad;
}
