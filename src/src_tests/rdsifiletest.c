#include "../indexrds.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int compare_indexes(const rdsi_index_t *a, const rdsi_index_t *b, char *err, size_t err_sz) {
    if (a->header.index_version != b->header.index_version ||
        a->header.seek_mode != b->header.seek_mode ||
        a->header.serial_mode != b->header.serial_mode ||
        a->header.serial_type != b->header.serial_type ||
        memcmp(a->header.magic, b->header.magic, 5) != 0 ||
        a->header.target_size != b->header.target_size ||
        a->header.target_mtime != b->header.target_mtime ||
        a->header.target_crc != b->header.target_crc ||
        a->header.serial_format_vers != b->header.serial_format_vers ||
        a->header.format_write_vers != b->header.format_write_vers ||
        a->header.min_read_vers != b->header.min_read_vers ||
        a->header.data_start_voffset != b->header.data_start_voffset ||
        a->names_ref_idx != b->names_ref_idx ||
        a->class_ref_idx != b->class_ref_idx) {
        snprintf(err, err_sz, "header scalar mismatch");
        return 1;
    }
    if (a->header.encod_str_bytes != b->header.encod_str_bytes ||
        (a->header.encod_str_bytes > 0 &&
         memcmp(a->header.encod_str, b->header.encod_str, (size_t)a->header.encod_str_bytes) != 0)) {
        snprintf(err, err_sz, "encod_str mismatch");
        return 1;
    }
    if (a->header.raw_header_nbytes != b->header.raw_header_nbytes ||
        (a->header.raw_header_nbytes > 0 &&
         memcmp(a->header.raw_header, b->header.raw_header, a->header.raw_header_nbytes) != 0)) {
        snprintf(err, err_sz, "raw_header mismatch");
        return 1;
    }
    if (a->ref_table.extent.n_used != b->ref_table.extent.n_used ||
        (a->ref_table.extent.n_used > 0 &&
         memcmp(a->ref_table.ref_table, b->ref_table.ref_table,
                a->ref_table.extent.n_used * sizeof(rdsi_ref_row_t)) != 0)) {
        snprintf(err, err_sz, "ref_table mismatch");
        return 1;
    }
    if (a->ref_event_table.extent.n_used != b->ref_event_table.extent.n_used ||
        (a->ref_event_table.extent.n_used > 0 &&
         memcmp(a->ref_event_table.events, b->ref_event_table.events,
                a->ref_event_table.extent.n_used * sizeof(rdsi_ref_event_t)) != 0)) {
        snprintf(err, err_sz, "ref_event_table mismatch");
        return 1;
    }
    if (a->elt_table.extent.n_used != b->elt_table.extent.n_used ||
        (a->elt_table.extent.n_used > 0 &&
         memcmp(a->elt_table.elt_table, b->elt_table.elt_table,
                a->elt_table.extent.n_used * sizeof(rdsi_elt_row_t)) != 0)) {
        snprintf(err, err_sz, "elt_table mismatch");
        return 1;
    }
    if (a->name_table.extent.n_used != b->name_table.extent.n_used ||
        (a->name_table.extent.n_used > 0 &&
         memcmp(a->name_table.name_table, b->name_table.name_table,
                a->name_table.extent.n_used * sizeof(rdsi_name_row_t)) != 0)) {
        snprintf(err, err_sz, "name_table mismatch");
        return 1;
    }
    if (a->class_table.extent.n_used != b->class_table.extent.n_used ||
        (a->class_table.extent.n_used > 0 &&
         memcmp(a->class_table.name_table, b->class_table.name_table,
                a->class_table.extent.n_used * sizeof(rdsi_name_row_t)) != 0)) {
        snprintf(err, err_sz, "class_table mismatch");
        return 1;
    }
    if (a->string_pool.pool_nbytes != b->string_pool.pool_nbytes ||
        (a->string_pool.pool_nbytes > 0 &&
         memcmp(a->string_pool.pool, b->string_pool.pool, (size_t)a->string_pool.pool_nbytes) != 0)) {
        snprintf(err, err_sz, "string_pool mismatch");
        return 1;
    }
    if (a->seek_table.seek_mode != b->seek_table.seek_mode ||
        a->seek_table.seek_row_bytes != b->seek_table.seek_row_bytes ||
        a->seek_table.n_seek_rows != b->seek_table.n_seek_rows ||
        (a->seek_table.n_seek_rows > 0 && a->seek_table.seek_row_bytes > 0 &&
         memcmp(a->seek_table.seek_data, b->seek_table.seek_data,
                (size_t)a->seek_table.n_seek_rows * (size_t)a->seek_table.seek_row_bytes) != 0)) {
        snprintf(err, err_sz, "seek_table mismatch");
        return 1;
    }
    const rdsi_seek_table_t *a_st[2] = { &a->strsxp_lookup.strsxp_registry, &a->strsxp_lookup.charsxp_chkpts };
    const rdsi_seek_table_t *b_st[2] = { &b->strsxp_lookup.strsxp_registry, &b->strsxp_lookup.charsxp_chkpts };
    for (int k = 0; k < 2; k++) {
        if (a_st[k]->seek_mode != b_st[k]->seek_mode ||
            a_st[k]->seek_row_bytes != b_st[k]->seek_row_bytes ||
            a_st[k]->n_seek_rows != b_st[k]->n_seek_rows ||
            (a_st[k]->n_seek_rows > 0 && a_st[k]->seek_row_bytes > 0 &&
             memcmp(a_st[k]->seek_data, b_st[k]->seek_data,
                    (size_t)a_st[k]->n_seek_rows * (size_t)a_st[k]->seek_row_bytes) != 0)) {
            snprintf(err, err_sz, "strsxp_lookup[%d] mismatch", k);
            return 1;
        }
    }
    if ((a->filename == NULL) != (b->filename == NULL) ||
        (a->filename && strcmp(a->filename, b->filename) != 0)) {
        snprintf(err, err_sz, "filename mismatch");
        return 1;
    }
    return 0;
}

static int extract_to_buf(rdsi_index_t *index, const char *rds_path, const char *query,
                          uint8_t **buf_out, size_t *len_out) {
    rdsi_matchset_t ms = {0};
    if (apply_rdsipath(index, query, &ms) != RDSI_SUCCESS || ms.elts.n_used != 1) {
        free(ms.elt_idxs);
        return 1;
    }
    uint32_t elt_idx = ms.elt_idxs[0];
    free(ms.elt_idxs);

    rdsi_input_t *strm = create_rdsi_stream(rds_path, raw, 0);
    if (!strm) return 1;
    rdsi_extractor_t ext = {0};
    if (init_extractor(index, strm, elt_idx, &ext) != RDSI_SUCCESS) {
        free_extractor(&ext);
        free_rdsi_input(strm);
        return 1;
    }

    size_t total = 0;
    for (uint32_t i = 0; i < ext.plan->blocks.n_used; i++) {
        total += (size_t)ext.plan->redir_blocks[i].nbytes;
    }
    uint8_t *buf = malloc(total > 0 ? total : 1);
    if (!buf) {
        free_extractor(&ext);
        free_rdsi_input(strm);
        return 1;
    }
    size_t got = 0;
    rdsi_return_t rc = rdsi_read_redir_stream(&ext, buf, total, &got);
    free_extractor(&ext);
    free_rdsi_input(strm);
    if (rc != RDSI_SUCCESS || got != total) {
        free(buf);
        return 1;
    }
    *buf_out = buf;
    *len_out = total;
    return 0;
}

static int test_roundtrip_file(const char *rds_path) {
    rdsi_input_t *strm = create_rdsi_stream(rds_path, raw, 0);
    if (!strm) {
        printf("[FAIL] roundtrip %-40s (open failed)\n", rds_path);
        return 1;
    }
    rdsi_index_t *orig = build_rdsi_index(strm);
    free_rdsi_input(strm);
    if (!orig || orig->first_error.err_code != RDSI_SUCCESS) {
        printf("[FAIL] roundtrip %-40s (build_rdsi_index failed)\n", rds_path);
        free_rdsi_index(orig);
        return 1;
    }

    FILE *fp = tmpfile();
    if (!fp) {
        printf("[FAIL] roundtrip %-40s (tmpfile failed)\n", rds_path);
        free_rdsi_index(orig);
        return 1;
    }
    rdsi_return_t wrc = write_rdsi_file(orig, fp);
    if (wrc != RDSI_SUCCESS) {
        printf("[FAIL] roundtrip %-40s (write_rdsi_file rc=%d)\n", rds_path, (int)wrc);
        fclose(fp);
        free_rdsi_index(orig);
        return 1;
    }
    rewind(fp);

    rdsi_index_t *reloaded = NULL;
    rdsi_return_t rrc = read_rdsi_file(fp, rds_path, &reloaded);
    fclose(fp);
    if (rrc != RDSI_SUCCESS || !reloaded) {
        printf("[FAIL] roundtrip %-40s (read_rdsi_file rc=%d)\n", rds_path, (int)rrc);
        free_rdsi_index(orig);
        return 1;
    }

    char err[128] = {0};
    int cmp = compare_indexes(orig, reloaded, err, sizeof(err));
    rdsi_return_t fresh = rdsi_index_freshness(reloaded);
    free_rdsi_index(orig);
    free_rdsi_index(reloaded);

    if (cmp != 0) {
        printf("[FAIL] roundtrip %-40s (%s)\n", rds_path, err);
        return 1;
    }
    if (fresh != RDSI_SUCCESS) {
        printf("[FAIL] roundtrip %-40s (freshness rc=%d)\n", rds_path, (int)fresh);
        return 1;
    }
    printf("[PASS] roundtrip %-40s (exact table & header match)\n", rds_path);
    return 0;
}

static int test_reloaded_extract(const char *rds_path, const char *query) {
    rdsi_input_t *strm = create_rdsi_stream(rds_path, raw, 0);
    rdsi_index_t *orig = build_rdsi_index(strm);
    free_rdsi_input(strm);
    if (!orig || orig->first_error.err_code != RDSI_SUCCESS) {
        free_rdsi_index(orig);
        printf("[FAIL] reloaded extract %-32s (index build failed)\n", query);
        return 1;
    }

    FILE *fp = tmpfile();
    if (!fp || write_rdsi_file(orig, fp) != RDSI_SUCCESS) {
        if (fp) fclose(fp);
        free_rdsi_index(orig);
        printf("[FAIL] reloaded extract %-32s (write failed)\n", query);
        return 1;
    }
    rewind(fp);
    rdsi_index_t *reloaded = NULL;
    if (read_rdsi_file(fp, rds_path, &reloaded) != RDSI_SUCCESS) {
        fclose(fp);
        free_rdsi_index(orig);
        printf("[FAIL] reloaded extract %-32s (read failed)\n", query);
        return 1;
    }
    fclose(fp);

    uint8_t *buf_orig = NULL, *buf_rel = NULL;
    size_t len_orig = 0, len_rel = 0;
    int e1 = extract_to_buf(orig, rds_path, query, &buf_orig, &len_orig);
    int e2 = extract_to_buf(reloaded, rds_path, query, &buf_rel, &len_rel);
    free_rdsi_index(orig);
    free_rdsi_index(reloaded);

    int ok = (e1 == 0 && e2 == 0 && len_orig == len_rel &&
              memcmp(buf_orig, buf_rel, len_orig) == 0);
    free(buf_orig);
    free(buf_rel);
    if (!ok) {
        printf("[FAIL] reloaded extract %-32s (stream mismatch)\n", query);
        return 1;
    }
    printf("[PASS] reloaded extract %-32s (%zu bytes identical)\n", query, len_orig);
    return 0;
}

static int test_corrupt_case(const char *label, const uint8_t *bytes, size_t nbytes,
                             rdsi_return_t expect_rc) {
    FILE *fp = tmpfile();
    if (!fp) return 1;
    if (nbytes > 0 && fwrite(bytes, 1, nbytes, fp) != nbytes) {
        fclose(fp);
        return 1;
    }
    rewind(fp);
    rdsi_index_t *out = NULL;
    rdsi_return_t rc = read_rdsi_file(fp, "tests/test_data/test.rds", &out);
    fclose(fp);
    if (out != NULL) {
        free_rdsi_index(out);
        printf("[FAIL] corrupt %-34s (non-NULL index returned on error)\n", label);
        return 1;
    }
    if (rc != expect_rc) {
        printf("[FAIL] corrupt %-34s (got rc=%d, expected %d)\n", label, (int)rc, (int)expect_rc);
        return 1;
    }
    printf("[PASS] corrupt %-34s (rc=%d)\n", label, (int)rc);
    return 0;
}

int main(void) {
    int passed = 0, failed = 0;

    /* 1. Exact round-trip on all 8 fixtures (4 raw + 2 gzip/zran + 2 bgzf) */
    const char *fixtures[] = {
        "tests/test_data/test.rds",
        "tests/test_data/grow_test.rds",
        "tests/test_data/str_dedup_test.rds",
        "tests/test_data/lm_test.rds",
        "tests/test_data/test_gz.rds",
        "tests/test_data/zran_multi_gz.rds",
        "tests/test_data/test_bgzf.rds",
        "tests/test_data/multi_bgzf.rds",
        "tests/test_data/test_bz2.rds",
        "tests/test_data/multi_bz2.rds",
        "tests/test_data/rle_bz2.rds",
        "tests/test_data/test_xz.rds",
        "tests/test_data/multi_xz.rds",
        "tests/test_data/test.RData",
        "tests/test_data/test_v2.rds",
        "tests/test_data/test_v2.RData"
    };
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); i++) {
        if (test_roundtrip_file(fixtures[i]) == 0) passed++;
        else failed++;
    }

    /* 1b. Verify zran_multi_gz.rds actually built multiple seek checkpoints and respects custom zran_span */
    {
        rdsi_input_t *zs = create_rdsi_stream("tests/test_data/zran_multi_gz.rds", raw, 0);
        rdsi_index_t *zi = build_rdsi_index(zs);
        free_rdsi_input(zs);
        rdsi_input_t *zs_small = create_rdsi_stream("tests/test_data/zran_multi_gz.rds", raw, 512 * 1024);
        rdsi_index_t *zi_small = build_rdsi_index(zs_small);
        free_rdsi_input(zs_small);
        if (zi && zi->first_error.err_code == RDSI_SUCCESS &&
            zi->header.seek_mode == zran && zi->seek_table.n_seek_rows >= 2) {
            printf("[PASS] zran checkpoints on zran_multi_gz.rds (%" PRIu64 " checkpoints)\n",
                   zi->seek_table.n_seek_rows);
            passed++;
        } else {
            printf("[FAIL] zran checkpoints on zran_multi_gz.rds (n_seek_rows=%" PRIu64 ")\n",
                   zi ? zi->seek_table.n_seek_rows : 0);
            failed++;
        }
        if (zi && zi_small && zi_small->first_error.err_code == RDSI_SUCCESS &&
            zi_small->seek_table.n_seek_rows > zi->seek_table.n_seek_rows) {
            printf("[PASS] custom zran_span (512 KiB -> %" PRIu64 " checkpoints vs %" PRIu64 " default)\n",
                   zi_small->seek_table.n_seek_rows, zi->seek_table.n_seek_rows);
            passed++;
        } else {
            printf("[FAIL] custom zran_span (512 KiB -> %" PRIu64 " vs %" PRIu64 " default)\n",
                   zi_small ? zi_small->seek_table.n_seek_rows : 0,
                   zi ? zi->seek_table.n_seek_rows : 0);
            failed++;
        }
        free_rdsi_index(zi_small);
        free_rdsi_index(zi);
    }

    /* 1c. Verify multi_bgzf.rds auto-detects BGZF, builds 16-byte checkpoints, and errors cleanly past EOF */
    {
        rdsi_input_t *bs = create_rdsi_stream("tests/test_data/multi_bgzf.rds", raw, 0);
        rdsi_index_t *bi = build_rdsi_index(bs);
        free_rdsi_input(bs);
        if (bi && bi->first_error.err_code == RDSI_SUCCESS &&
            bi->header.seek_mode == bgzf &&
            bi->seek_table.seek_row_bytes == sizeof(rdsi_bgzf_point_t) &&
            bi->seek_table.n_seek_rows >= 80) {
            printf("[PASS] bgzf checkpoints on multi_bgzf.rds (%" PRIu64 " checkpoints, %" PRIu64 " B/row)\n",
                   bi->seek_table.n_seek_rows, bi->seek_table.seek_row_bytes);
            passed++;
        } else {
            printf("[FAIL] bgzf checkpoints on multi_bgzf.rds (mode=%d, n_seek_rows=%" PRIu64 ")\n",
                   bi ? (int)bi->header.seek_mode : -1,
                   bi ? bi->seek_table.n_seek_rows : 0);
            failed++;
        }

        // Past-EOF seek and skip bounds checks
        rdsi_input_t *bs_oob = create_rdsi_stream("tests/test_data/test_bgzf.rds", raw, 0);
        rdsi_index_t *bi_oob = build_rdsi_index(bs_oob);
        if (bs_oob && bi_oob && bi_oob->header.seek_mode == bgzf) {
            rdsi_block_stream_t *braw = (rdsi_block_stream_t *)bs_oob->stream;
            braw->seek_table = &bi_oob->seek_table;
            braw->indexing = false;
            rdsi_return_t r_seek = bs_oob->seek(bs_oob, 1000000);
            rdsi_return_t r_skip = bs_oob->skip(bs_oob, 1000000);
            rdsi_return_t r_wrap = bs_oob->skip(bs_oob, UINT64_MAX);
            if (r_seek == RDSI_READ_ERR && r_skip == RDSI_READ_ERR && r_wrap == RDSI_READ_ERR) {
                printf("[PASS] bgzf past-EOF seek/skip/overflow return RDSI_READ_ERR\n");
                passed++;
            } else {
                printf("[FAIL] bgzf past-EOF (seek=%d skip=%d wrap=%d)\n",
                       (int)r_seek, (int)r_skip, (int)r_wrap);
                failed++;
            }
        } else {
            printf("[FAIL] bgzf past-EOF setup failed\n");
            failed++;
        }
        free_rdsi_input(bs_oob);
        free_rdsi_index(bi_oob);
        free_rdsi_index(bi);
    }

    /* 1d. Verify multi_bz2.rds auto-detects bzip2, builds 24-byte checkpoints, handles RLE1 growth, and errors cleanly past EOF */
    {
        rdsi_input_t *bzs = create_rdsi_stream("tests/test_data/multi_bz2.rds", raw, 0);
        rdsi_index_t *bzi = build_rdsi_index(bzs);
        free_rdsi_input(bzs);
        if (bzi && bzi->first_error.err_code == RDSI_SUCCESS &&
            bzi->header.seek_mode == bzip2 &&
            bzi->seek_table.seek_row_bytes == sizeof(rdsi_bz2_point_t) &&
            bzi->seek_table.n_seek_rows >= 2) {
            printf("[PASS] bzip2 checkpoints on multi_bz2.rds (%" PRIu64 " checkpoints, %" PRIu64 " B/row)\n",
                   bzi->seek_table.n_seek_rows, bzi->seek_table.seek_row_bytes);
            passed++;
        } else {
            printf("[FAIL] bzip2 checkpoints on multi_bz2.rds (mode=%d, n_seek_rows=%" PRIu64 ")\n",
                   bzi ? (int)bzi->header.seek_mode : -1,
                   bzi ? bzi->seek_table.n_seek_rows : 0);
            failed++;
        }

        // Past-EOF seek and skip bounds checks
        rdsi_input_t *bzs_oob = create_rdsi_stream("tests/test_data/test_bz2.rds", raw, 0);
        rdsi_index_t *bzi_oob = build_rdsi_index(bzs_oob);
        if (bzs_oob && bzi_oob && bzi_oob->header.seek_mode == bzip2) {
            rdsi_block_stream_t *braw = (rdsi_block_stream_t *)bzs_oob->stream;
            braw->seek_table = &bzi_oob->seek_table;
            braw->indexing = false;
            rdsi_return_t r_seek = bzs_oob->seek(bzs_oob, 1000000);
            rdsi_return_t r_skip = bzs_oob->skip(bzs_oob, 1000000);
            rdsi_return_t r_wrap = bzs_oob->skip(bzs_oob, UINT64_MAX);
            if (r_seek == RDSI_READ_ERR && r_skip == RDSI_READ_ERR && r_wrap == RDSI_READ_ERR) {
                printf("[PASS] bzip2 past-EOF seek/skip/overflow return RDSI_READ_ERR\n");
                passed++;
            } else {
                printf("[FAIL] bzip2 past-EOF (seek=%d skip=%d wrap=%d)\n",
                       (int)r_seek, (int)r_skip, (int)r_wrap);
                failed++;
            }
        } else {
            printf("[FAIL] bzip2 past-EOF setup failed\n");
            failed++;
        }
        free_rdsi_input(bzs_oob);
        free_rdsi_index(bzi_oob);
        free_rdsi_index(bzi);
    }

    /* 1e. Verify multi_xz.rds auto-detects xz, builds 24-byte checkpoints, and errors cleanly past EOF */
    {
        rdsi_input_t *xzs = create_rdsi_stream("tests/test_data/multi_xz.rds", raw, 0);
        rdsi_index_t *xzi = build_rdsi_index(xzs);
        free_rdsi_input(xzs);
        if (xzi && xzi->first_error.err_code == RDSI_SUCCESS &&
            xzi->header.seek_mode == xz &&
            xzi->seek_table.seek_row_bytes == sizeof(rdsi_xz_point_t) &&
            xzi->seek_table.n_seek_rows >= 2) {
            printf("[PASS] xz checkpoints on multi_xz.rds (%" PRIu64 " checkpoints, %" PRIu64 " B/row)\n",
                   xzi->seek_table.n_seek_rows, xzi->seek_table.seek_row_bytes);
            passed++;
        } else {
            printf("[FAIL] xz checkpoints on multi_xz.rds (mode=%d, n_seek_rows=%" PRIu64 ")\n",
                   xzi ? (int)xzi->header.seek_mode : -1,
                   xzi ? xzi->seek_table.n_seek_rows : 0);
            failed++;
        }

        // Past-EOF seek and skip bounds checks
        rdsi_input_t *xzs_oob = create_rdsi_stream("tests/test_data/test_xz.rds", raw, 0);
        rdsi_index_t *xzi_oob = build_rdsi_index(xzs_oob);
        if (xzs_oob && xzi_oob && xzi_oob->header.seek_mode == xz) {
            rdsi_block_stream_t *braw = (rdsi_block_stream_t *)xzs_oob->stream;
            braw->seek_table = &xzi_oob->seek_table;
            braw->indexing = false;
            rdsi_return_t r_seek = xzs_oob->seek(xzs_oob, 1000000);
            rdsi_return_t r_skip = xzs_oob->skip(xzs_oob, 1000000);
            rdsi_return_t r_wrap = xzs_oob->skip(xzs_oob, UINT64_MAX);
            if (r_seek == RDSI_READ_ERR && r_skip == RDSI_READ_ERR && r_wrap == RDSI_READ_ERR) {
                printf("[PASS] xz past-EOF seek/skip/overflow return RDSI_READ_ERR\n");
                passed++;
            } else {
                printf("[FAIL] xz past-EOF (seek=%d skip=%d wrap=%d)\n",
                       (int)r_seek, (int)r_skip, (int)r_wrap);
                failed++;
            }
        } else {
            printf("[FAIL] xz past-EOF setup failed\n");
            failed++;
        }
        free_rdsi_input(xzs_oob);
        free_rdsi_index(xzi_oob);
        free_rdsi_index(xzi);
    }

    /* 2. End-to-end query + extract from reloaded .rdsi (raw + zran + bgzf + bzip2) */
    if (test_reloaded_extract("tests/test_data/test.rds", "/s4/@class/@package") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/test.rds", "/fn") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/str_dedup_test.rds", "/branch_b/shared_b/@overlap_attr") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/str_dedup_test.rds", "/rep_chr") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/test_gz.rds", "/s4/@class/@package") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/zran_multi_gz.rds", "/tail_val") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/zran_multi_gz.rds", "/tail_val/@note") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/zran_multi_gz.rds", "/mid_chr") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/test_bgzf.rds", "/s4/@class/@package") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/multi_bgzf.rds", "/tail_val") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/multi_bgzf.rds", "/tail_val/@note") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/multi_bgzf.rds", "/mid_chr") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/test_bz2.rds", "/s4/@class/@package") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/multi_bz2.rds", "/tail_val") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/multi_bz2.rds", "/tail_val/@note") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/multi_bz2.rds", "/mid_chr") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/test_xz.rds", "/s4/@class/@package") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/multi_xz.rds", "/tail_val") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/multi_xz.rds", "/tail_val/@note") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/multi_xz.rds", "/mid_chr") == 0) passed++; else failed++;
    if (test_reloaded_extract("tests/test_data/rle_bz2.rds", "/tail_val") == 0) passed++; else failed++;

    /* 3. Corrupt / negative .rdsi tests */
    rdsi_input_t *strm = create_rdsi_stream("tests/test_data/test.rds", raw, 0);
    rdsi_index_t *base = build_rdsi_index(strm);
    free_rdsi_input(strm);
    FILE *base_fp = tmpfile();
    if (!base || !base_fp || write_rdsi_file(base, base_fp) != RDSI_SUCCESS) {
        printf("[FAIL] could not serialize base index for corrupt tests\n");
        if (base_fp) fclose(base_fp);
        free_rdsi_index(base);
        return 1;
    }
    long base_len = ftell(base_fp);
    rewind(base_fp);
    uint8_t *good_bytes = malloc((size_t)base_len);
    if (!good_bytes || fread(good_bytes, 1, (size_t)base_len, base_fp) != (size_t)base_len) {
        fclose(base_fp);
        free(good_bytes);
        free_rdsi_index(base);
        return 1;
    }
    fclose(base_fp);

    /* 3a. Bad magic */
    uint8_t *mut = malloc((size_t)base_len);
    memcpy(mut, good_bytes, (size_t)base_len);
    mut[0] = 'X';
    if (test_corrupt_case("bad magic", mut, (size_t)base_len, RDSI_FORMAT_ERR) == 0) passed++; else failed++;

    /* 3b. Wrong endian byte (byte 4) */
    memcpy(mut, good_bytes, (size_t)base_len);
    mut[4] = (uint8_t)(mut[4] ? 0 : 1);
    if (test_corrupt_case("wrong endian byte", mut, (size_t)base_len, RDSI_UNSUPPORTED_ERR) == 0) passed++; else failed++;

    /* 3c. Truncated mid-header */
    if (test_corrupt_case("truncated mid-header (12 B)", good_bytes, 12, RDSI_READ_ERR) == 0) passed++; else failed++;

    /* 3d. Truncated mid-body / elt_table */
    if (test_corrupt_case("truncated mid-body", good_bytes, (size_t)base_len / 2, RDSI_READ_ERR) == 0) passed++; else failed++;

    /* 3e. Negative encod_str_bytes (int32_t right after data_start_voffset)
       Header layout before encod_str_bytes:
       magic(4) + endian(1) + index_version(4) + seek_mode(4) + serial_mode(1) + serial_type(4)
       + target_magic(5) + target_size(8) + target_mtime(8) + serial_format_vers(4)
       + format_write_vers(4) + min_read_vers(4) + data_start_voffset(8) = 59 bytes */
    memcpy(mut, good_bytes, (size_t)base_len);
    int32_t neg_len = -5;
    memcpy(mut + 63, &neg_len, sizeof(neg_len));
    if (test_corrupt_case("negative encod_str_bytes", mut, (size_t)base_len, RDSI_FORMAT_ERR) == 0) passed++; else failed++;

    /* 3f. write_rdsi_file rejects an errored index */
    base->first_error.err_code = RDSI_FORMAT_ERR;
    FILE *rej_fp = tmpfile();
    rdsi_return_t rej_rc = write_rdsi_file(base, rej_fp);
    fclose(rej_fp);
    if (rej_rc == RDSI_FORMAT_ERR) {
        printf("[PASS] write_rdsi_file rejects errored index (rc=%d)\n", (int)rej_rc);
        passed++;
    } else {
        printf("[FAIL] write_rdsi_file accepted errored index (rc=%d)\n", (int)rej_rc);
        failed++;
    }

    free(mut);
    free(good_bytes);
    free_rdsi_index(base);

    printf("RDSI file summary: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
