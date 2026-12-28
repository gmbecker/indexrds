#include <stdio.h>
#include "../indexrds.h"
#include "tsv_reader.h"

rdsi_input_t *create_rdsi_stream(const char *filename, seek_mode_t file_type, offset zran_span);
void free_rdsi_input(rdsi_input_t *stream);

static int check_query(rdsi_index_t *index, const char *label, const char *path_str,
                       const uint32_t *exp_elts, uint32_t exp_n) {
    rdsi_matchset_t res = {0};
    rdsi_return_t failure = apply_rdsipath(index, path_str, &res);
    int ok = (failure == RDSI_SUCCESS && res.elts.n_used == exp_n);
    if (ok) {
        for (uint32_t i = 0; i < exp_n; i++) {
            if (res.elt_idxs[i] != exp_elts[i]) {
                ok = 0;
                break;
            }
        }
    }
    if (ok) {
        printf("[PASS] %-30s  \"%s\" -> %u match(es)\n", label, path_str, res.elts.n_used);
    } else {
        printf("[FAIL] %-30s  \"%s\" err=%d got %u [", label, path_str, (int)failure, res.elts.n_used);
        for (uint32_t i = 0; i < res.elts.n_used; i++) {
            printf("%s%u", i ? "," : "", res.elt_idxs[i]);
        }
        printf("] exp %u [", exp_n);
        for (uint32_t i = 0; i < exp_n; i++) {
            printf("%s%u", i ? "," : "", exp_elts[i]);
        }
        printf("]\n");
    }
    free(res.elt_idxs);
    return ok ? 0 : 1;
}

static int check_error(rdsi_index_t *index, const char *label, const char *path_str) {
    rdsi_matchset_t res = {0};
    rdsi_return_t failure = apply_rdsipath(index, path_str, &res);
    int ok = (failure != RDSI_SUCCESS);
    if (ok) {
        printf("[PASS] %-30s  \"%s\" -> err=%d\n", label, path_str, (int)failure);
    } else {
        printf("[FAIL] %-30s  \"%s\" expected error, got RDSI_SUCCESS (%u match(es))\n",
               label, path_str, res.elts.n_used);
    }
    free(res.elt_idxs);
    return ok ? 0 : 1;
}

static int check_class_vec(const rdsi_index_t *index, const char *label,
                           uint32_t elt_idx, const char *const *exp,
                           uint32_t exp_n) {
    uint32_t n_cls = 0;
    const rdsi_name_row_t *rows = rdsi_lookup_elt_class(index, elt_idx, &n_cls);
    int ok = (n_cls == exp_n) && ((exp_n == 0) ? (rows == NULL) : (rows != NULL));
    if (ok) {
        for (uint32_t i = 0; i < exp_n; i++) {
            rdsi_name_row_t r = rows[i];
            if (!exp[i]) {
                if (r.str_nbytes != -1) { ok = 0; break; }
            } else {
                size_t elen = strlen(exp[i]);
                if (r.str_nbytes < 0 || (size_t)r.str_nbytes != elen ||
                    (elen > 0 &&
                     (!rdsi_valid_pool_slice(r.str_offset, r.str_nbytes,
                                             index->string_pool.pool_nbytes) ||
                      memcmp(index->string_pool.pool + r.str_offset, exp[i], elen) != 0))) {
                    ok = 0;
                    break;
                }
            }
        }
    }
    if (ok) {
        printf("[PASS] %-30s  elt=%u -> %u class(es)\n", label, elt_idx, n_cls);
    } else {
        printf("[FAIL] %-30s  elt=%u got %u class(es), exp %u\n", label, elt_idx, n_cls, exp_n);
    }
    return ok ? 0 : 1;
}

static int check_top_level_ors(const char *label, const char *path_str,
                               rdsi_return_t exp_rc, const uint32_t *exp_pos,
                               uint32_t exp_n) {
    uint32_t buf[256] = {0};
    uint32_t n_out = UINT32_MAX;
    rdsi_return_t rc = find_top_level_ors(path_str, buf, &n_out);
    int ok = (rc == exp_rc);
    if (ok && exp_rc == RDSI_SUCCESS) {
        if (n_out != exp_n) {
            ok = 0;
        } else {
            for (uint32_t i = 0; i < exp_n; i++) {
                if (buf[i] != exp_pos[i]) {
                    ok = 0;
                    break;
                }
            }
        }
    }
    const char *disp = path_str ? path_str : "(NULL)";
    if (ok) {
        if (exp_rc == RDSI_SUCCESS)
            printf("[PASS] %-30s  \"%s\" -> %u or(s)\n", label, disp, n_out);
        else
            printf("[PASS] %-30s  \"%s\" -> err=%d\n", label, disp, (int)rc);
    } else {
        printf("[FAIL] %-30s  \"%s\" rc=%d (exp %d) n=%u (exp %u)\n",
               label, disp, (int)rc, (int)exp_rc, n_out, exp_n);
    }
    return ok ? 0 : 1;
}

#define RUN_ORS(label, path, ...) do { \
    const uint32_t exp_[] = { __VA_ARGS__ }; \
    if (check_top_level_ors((label), (path), RDSI_SUCCESS, exp_, \
                            (uint32_t)(sizeof(exp_)/sizeof(exp_[0]))) == 0) \
        passed++; else failed++; \
} while (0)

#define RUN_ORS_NONE(label, path) do { \
    if (check_top_level_ors((label), (path), RDSI_SUCCESS, NULL, 0) == 0) \
        passed++; else failed++; \
} while (0)

#define RUN_ORS_ERR(label, path, exp_rc) do { \
    if (check_top_level_ors((label), (path), (exp_rc), NULL, 0) == 0) \
        passed++; else failed++; \
} while (0)

#define MAX_FIXTURE_CACHE 32

typedef struct {
    char name[128];
    rdsi_input_t *stream;
    rdsi_index_t *index;
} fixture_entry_t;

static rdsi_index_t *get_fixture_index(fixture_entry_t *cache, int *n_cached,
                                       const char *fixture_name) {
    for (int i = 0; i < *n_cached; i++) {
        if (strcmp(cache[i].name, fixture_name) == 0) {
            return cache[i].index;
        }
    }
    if (*n_cached >= MAX_FIXTURE_CACHE) {
        fprintf(stderr, "Fixture cache full for %s\n", fixture_name);
        return NULL;
    }
    char full_path[512];
    snprintf(full_path, sizeof(full_path), "tests/test_data/%s", fixture_name);
    rdsi_input_t *stream = create_rdsi_stream(full_path, raw, 0);
    if (!stream) {
        fprintf(stderr, "Failed to open stream for %s\n", full_path);
        return NULL;
    }
    rdsi_index_t *index = build_rdsi_index(stream);
    if (!index || index->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index %s\n", full_path);
        free_rdsi_index(index);
        free_rdsi_input(stream);
        return NULL;
    }
    int slot = *n_cached;
    snprintf(cache[slot].name, sizeof(cache[slot].name), "%s", fixture_name);
    cache[slot].stream = stream;
    cache[slot].index = index;
    *n_cached = slot + 1;
    return index;
}

static void free_fixture_cache(fixture_entry_t *cache, int n_cached) {
    for (int i = 0; i < n_cached; i++) {
        free_rdsi_index(cache[i].index);
        free_rdsi_input(cache[i].stream);
    }
}

int main(int argc, char **argv) {
    const char *tsv_path = (argc > 1) ? argv[1] : "tests/test_data/rdsipath_cases.tsv";
    int passed = 0, failed = 0;

    fixture_entry_t cache[MAX_FIXTURE_CACHE];
    int n_cached = 0;

    /* --- 1. TSV-driven traversal tests --- */
    FILE *fp = fopen(tsv_path, "r");
    if (!fp) {
        fprintf(stderr, "Failed to open %s\n", tsv_path);
        return 1;
    }

    char line[4096];
    char *cols[16];
    int ncols;
    int tsv_cases = 0;

    tsv_skip_header(fp, line, sizeof(line));
    while ((ncols = tsv_next_row(fp, line, sizeof(line), cols, 16)) > 0) {
        if (ncols < 8) {
            printf("[FAIL] malformed TSV row (ncols=%d)\n", ncols);
            failed++;
            continue;
        }
        const char *label = cols[0];
        const char *path = cols[1];
        const char *fixture = cols[5];
        const char *access_ok_col = cols[6];
        const char *exp_elts_col = cols[7];

        if (strcmp(fixture, "-") == 0) {
            continue;
        }
        tsv_cases++;

        rdsi_index_t *index = get_fixture_index(cache, &n_cached, fixture);
        if (!index) {
            printf("[FAIL] %-30s  could not load fixture %s\n", label, fixture);
            failed++;
            continue;
        }

        if (strcmp(access_ok_col, "1") == 0) {
            uint32_t exp_elts[128];
            int exp_n = tsv_parse_u32_list(exp_elts_col, exp_elts, 128);
            if (exp_n < 0) {
                printf("[FAIL] %-30s  bad exp_elts '%s'\n", label, exp_elts_col);
                failed++;
                continue;
            }
            if (check_query(index, label, path, exp_elts, (uint32_t)exp_n) == 0) {
                passed++;
            } else {
                failed++;
            }
        } else if (strcmp(access_ok_col, "0") == 0) {
            if (check_error(index, label, path) == 0) {
                passed++;
            } else {
                failed++;
            }
        } else {
            printf("[FAIL] %-30s  bad access_ok '%s'\n", label, access_ok_col);
            failed++;
        }
    }
    fclose(fp);

    if (tsv_cases == 0) {
        printf("[FAIL] no access test cases loaded from %s\n", tsv_path);
        failed++;
    }

    /* --- 2. C-only class interning & rdsi_lookup_elt_class checks --- */
    rdsi_index_t *idx1 = get_fixture_index(cache, &n_cached, "test.rds");
    if (idx1) {
        const char *exp_s3[] = { "k" };
        const char *exp_s4[] = { "S" };
        if (check_class_vec(idx1, "class_table /s3", 9, exp_s3, 1) == 0) passed++; else failed++;
        if (check_class_vec(idx1, "class_table /s4", 10, exp_s4, 1) == 0) passed++; else failed++;
        if (check_class_vec(idx1, "class_table /int (none)", 3, NULL, 0) == 0) passed++; else failed++;
        if (idx1->class_table.extent.n_used == 2) {
            printf("[PASS] %-30s  n_classes=2\n", "class_table count (test.rds)");
            passed++;
        } else {
            printf("[FAIL] %-30s  got n_classes=%u exp 2\n", "class_table count (test.rds)",
                   idx1->class_table.extent.n_used);
            failed++;
        }
    } else {
        failed++;
    }

    free_fixture_cache(cache, n_cached);

    /* --- 3. Unit tests for find_top_level_ors --- */
    /* No top-level '|' */
    RUN_ORS_NONE("ors: root /",               "/");
    RUN_ORS_NONE("ors: plain path",           "/a/b/c");
    RUN_ORS_NONE("ors: squote pipe at end",   "/'a|b'");
    RUN_ORS_NONE("ors: dquote pipe at end",   "/\"a|b\"");
    RUN_ORS_NONE("ors: bracket squote pipe",  "/*[@@class = 'a|b']");
    RUN_ORS_NONE("ors: unclosed delim in sq", "/'a(b[c'");
    RUN_ORS_NONE("ors: close delim in dq",    "/\"a)b]c\"");
    RUN_ORS_NONE("ors: dquote in squote",     "/'don\"t'");
    RUN_ORS_NONE("ors: squote in dquote",     "/\"don't\"");
    RUN_ORS_NONE("ors: quoted double pipe",   "/'a||b'");

    /* Valid top-level '|' */
    RUN_ORS("ors: simple 2-way",              "/a|/b",                                   2);
    RUN_ORS("ors: spaced 2-way",              "/a | /b",                                 3);
    RUN_ORS("ors: 3-way",                     "/a|/b|/c",                                2, 5);
    RUN_ORS("ors: unclosed delim in sq + |",  "/'a(b[c'|/d",                             8);
    RUN_ORS("ors: squote in dquote + |",      "/\"don't\"|/b",                           8);
    RUN_ORS("ors: dquotes in squote + |",     "/'say \"hi\"'|/b",                        11);
    RUN_ORS("ors: bracketed quotes + |",      "/*[@@class = 'a|b'] | /*[@@class = \"c|d\"]", 20);
    RUN_ORS("ors: chained brackets + |",      "/*[1][@@type = 'VECSXP']|/b",             24);

    /* Invalid paths */
    RUN_ORS_ERR("ors ERR: empty",             "",              RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: single pipe",       "|",             RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: leading pipe",      "|/a",           RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: trailing pipe",     "/a|",           RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: both ends pipe",    "|/a|",          RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: adjacent ||",       "/a||/b",        RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: unmatched )",       "/a/b)",         RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: unmatched ]",       "/a/b]",         RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: reversed )(",       "/a/)b(",        RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: reversed ][",       "/a/]b[",        RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: unclosed [",        "/a/*[1",        RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: unclosed squote",   "/'unclosed",    RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: unclosed dquote",   "/\"unclosed",   RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: unclosed mixed q",  "/'a\"",         RDSI_INVALID_PATH);

    /* API contract (NULL arguments) */
    RUN_ORS_ERR("ors ERR: NULL path",         NULL,            RDSI_INVALID_PATH);
    {
        uint32_t dummy_buf[4] = {0};
        uint32_t dummy_n = 0;
        if (find_top_level_ors("/a|/b", NULL, &dummy_n) == RDSI_INTERNAL_ERR) {
            printf("[PASS] %-30s  out=NULL -> err=%d\n", "ors ERR: NULL out", (int)RDSI_INTERNAL_ERR);
            passed++;
        } else {
            printf("[FAIL] %-30s  expected RDSI_INTERNAL_ERR\n", "ors ERR: NULL out");
            failed++;
        }
        if (find_top_level_ors("/a|/b", dummy_buf, NULL) == RDSI_INTERNAL_ERR) {
            printf("[PASS] %-30s  n_out=NULL -> err=%d\n", "ors ERR: NULL n_out", (int)RDSI_INTERNAL_ERR);
            passed++;
        } else {
            printf("[FAIL] %-30s  expected RDSI_INTERNAL_ERR\n", "ors ERR: NULL n_out");
            failed++;
        }
    }

    /* Step-level (a|b) alternation scanner tests */
    RUN_ORS_NONE("ors: paren alt only",       "/a/(b|c)/d");
    RUN_ORS_NONE("ors: multi paren alt",      "/a/(b|c|d)/(e|f)");
    RUN_ORS("ors: paren alt + top |",         "/a/(b|c)/d | /x/(y|z)",                   11);
    RUN_ORS("ors: quoted | in parens + |",    "/a/('b|c'|\"d|e\")|/f",                   16);
    RUN_ORS("ors: nested parens + |",         "/a/((b|c)|d)|/e",                         12);
    RUN_ORS("ors: quoted close in parens",    "/a/(')'|']')|/b",                         12);
    RUN_ORS_ERR("ors ERR: unclosed (",        "/a/(b|c",       RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: quote swallows )",  "/a/('b|c)",     RDSI_INVALID_PATH);
    RUN_ORS_ERR("ors ERR: || inside parens",  "/a/(b||c)",     RDSI_INVALID_PATH);

    printf("Access summary: %d passed, %d failed (total %d)\n", passed, failed, passed + failed);
    return failed ? 1 : 0;
}
