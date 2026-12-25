#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../indexrds.h"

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

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--str-tests") == 0) {
        return run_str_lite_tests(argv[2]);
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
