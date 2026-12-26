#include <stdio.h>
#include "../indexrds.h"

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

#define RUN_Q(idx, label, path, ...) do { \
    const uint32_t exp_[] = { __VA_ARGS__ }; \
    if (check_query((idx), (label), (path), exp_, (uint32_t)(sizeof(exp_)/sizeof(exp_[0]))) == 0) \
        passed++; else failed++; \
} while (0)

#define RUN_EMPTY(idx, label, path) do { \
    if (check_query((idx), (label), (path), NULL, 0) == 0) \
        passed++; else failed++; \
} while (0)

#define RUN_ERR(idx, label, path) do { \
    if (check_error((idx), (label), (path)) == 0) \
        passed++; else failed++; \
} while (0)

int main(void) {
    int passed = 0, failed = 0;

    /* --- 1. Queries on src/src_tests/data/test.rds --- */
    rdsi_input_t *s1 = create_rdsi_stream("src/src_tests/data/test.rds", raw, 0);
    rdsi_index_t *idx1 = build_rdsi_index(s1);
    if (!idx1 || idx1->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index src/src_tests/data/test.rds\n");
        return 1;
    }

    /* Bare & quoted child names */
    RUN_Q(idx1, "bare child /int",             "/int",                    3);
    RUN_Q(idx1, "bare child /s4",              "/s4",                     10);
    RUN_EMPTY(idx1, "missing child",           "/does_not_exist");
    RUN_Q(idx1, "single-quoted child",         "/'s3'",                   9);
    RUN_Q(idx1, "double-quoted child",         "/\"expr\"",               11);

    /* Wildcard */
    RUN_Q(idx1, "wildcard /*",                 "/*",                      1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17);

    /* Attributes (bare, quoted, chained) */
    RUN_Q(idx1, "root @names",                 "/@names",                 23);
    RUN_Q(idx1, "s3 @class",                   "/s3/@class",              18);
    RUN_Q(idx1, "s4 @a",                       "/s4/@a",                  20);
    RUN_Q(idx1, "s4 quoted @'class'",          "/s4/@'class'",            21);
    RUN_Q(idx1, "chained @class/@package",     "/s4/@class/@package",     19);
    RUN_EMPTY(idx1, "missing attribute",       "/s4/@nope");

    /* HERE (.) and PARENT (..) */
    RUN_Q(idx1, "root HERE /.",                "/.",                      0);
    RUN_Q(idx1, "mid-path HERE",               "/s4/./@a",                20);
    RUN_Q(idx1, "PARENT from attr",            "/s4/@a/..",               10);
    RUN_Q(idx1, "double PARENT",               "/s4/@class/@package/../..", 10);
    RUN_Q(idx1, "dedup PARENT /*/..",          "/*/..",                   0);
    RUN_Q(idx1, "dedup chained //.//@package", "//.//@package",           19);
    RUN_EMPTY(idx1, "PARENT of root",          "/..");

    /* Positional predicates */
    RUN_Q(idx1, "pos /*[1]",                   "/*[1]",                   1);
    RUN_Q(idx1, "pos /*[10]",                  "/*[10]",                  10);
    RUN_EMPTY(idx1, "pos out of bounds",       "/*[99]");
    RUN_Q(idx1, "NO_NAME pos /[3]",            "/[3]",                    3);
    RUN_Q(idx1, "attr pos /s4/@a[1]",          "/s4/@a[1]",               20);
    RUN_EMPTY(idx1, "attr pos /s4/@a[2]",      "/s4/@a[2]");

    /* Existence predicates & boolean chaining */
    RUN_Q(idx1, "exist [@class]",              "/*[@class]",              9, 10);
    RUN_Q(idx1, "exist [@a]",                  "/*[@a]",                  10);
    RUN_Q(idx1, "and [@class and @a]",         "/*[@class and @a]",       10);
    RUN_Q(idx1, "or [@a or @class]",           "/*[@a or @class]",        9, 10);
    RUN_Q(idx1, "chained [@class][@a]",        "/*[@class][@a]",          10);
    RUN_Q(idx1, "HERE with pred",              "/.[@names]",              0);
    RUN_EMPTY(idx1, "HERE failing pred",       "/.[@nonexistent]");

    /* Descendent (//) — root and non-root on test.rds */
    RUN_Q(idx1, "root // bare name",           "//s4",                    10);
    RUN_Q(idx1, "root // quoted name",         "//'s3'",                  9);
    RUN_EMPTY(idx1, "root // missing name",    "//does_not_exist");
    RUN_Q(idx1, "root // @class (2 hits)",     "//@class",                18, 21);
    RUN_Q(idx1, "root // nested @package",     "//@package",              19);
    RUN_Q(idx1, "root // quoted @'package'",   "//@'package'",            19);
    RUN_Q(idx1, "root // @class[@package]",    "//@class[@package]",      21);
    RUN_Q(idx1, "root // *[@class]",           "//*[@class]",             9, 10);
    RUN_Q(idx1, "root // *[@class and @a]",    "//*[@class and @a]",      10);
    RUN_Q(idx1, "root // *[1] multi-depth",    "//*[1]",                  1, 22);
    RUN_Q(idx1, "non-root /s4//@package",      "/s4//@package",           19);
    RUN_Q(idx1, "non-root /s4//@a",            "/s4//@a",                 20);
    RUN_Q(idx1, "non-root /s4//@class[@pkg]",  "/s4//@class[@package]",   21);
    RUN_Q(idx1, "non-root /s4//@a[1]",         "/s4//@a[1]",              20);
    RUN_EMPTY(idx1, "non-root /s4//@a[2]",     "/s4//@a[2]");
    RUN_Q(idx1, "non-root /*[@class]//@pkg",   "/*[@class]//@package",    19);
    RUN_Q(idx1, "non-root /*[@class]//@class", "/*[@class]//@class",      18, 21);
    RUN_Q(idx1, "non-root /expr//*[1]",        "/expr//*[1]",             22);
    RUN_EMPTY(idx1, "non-root /s3//@package",  "/s3//@package");

    /* Comparison predicates — string (@@type), numeric, boolean */
    RUN_Q(idx1, "cmp @@type = INTSXP",         "/*[@@type = 'INTSXP']",   3, 9);
    RUN_Q(idx1, "cmp @@type == S4SXP",         "/*[@@type == \"S4SXP\"]", 10);
    RUN_Q(idx1, "cmp @@type = CLOSXP",         "/*[@@type = 'CLOSXP']",   14, 15);
    RUN_Q(idx1, "cmp // @@type = LANGSXP",     "//*[@@type = 'LANGSXP']", 22);
    RUN_Q(idx1, "cmp non-root // @@type =",    "/s4//@a[@@type = 'INTSXP']",  20);
    RUN_Q(idx1, "cmp non-root // @@type !=",   "/s4//@a[@@type != 'STRSXP']", 20);
    RUN_EMPTY(idx1, "cmp @@type != same",      "/s4//@a[@@type != 'INTSXP']");
    RUN_EMPTY(idx1, "cmp @@type valid 0 hits", "/*[@@type = 'DOTSXP']");
    RUN_EMPTY(idx1, "cmp @@type unknown str",  "/*[@@type = 'NOT_A_TYPE']");
    RUN_Q(idx1, "cmp @class @@type != INTSXP", "/s3/@class[@@type != 'INTSXP']", 18);
    RUN_EMPTY(idx1, "cmp @class @@type != STR","/s3/@class[@@type != 'STRSXP']");

    RUN_Q(idx1, "cmp @@length = 3",            "/*[@@length = 3]",        6, 16);
    RUN_Q(idx1, "cmp @@length > 2",            "/*[@@length > 2]",        6, 16);
    RUN_Q(idx1, "cmp @@length >= 2",           "/*[@@length >= 2]",       2, 3, 4, 6, 16, 17);
    RUN_EMPTY(idx1, "cmp @@length < 0",        "/*[@@length < 0]");
    RUN_Q(idx1, "cmp @@length <= 1 & INTSXP",  "/*[@@length <= 1 and @@type = 'INTSXP']", 9);
    RUN_Q(idx1, "cmp @@n_kids > 0",            "/*[@@n_kids > 0]",        11);
    RUN_Q(idx1, "cmp @@n_kids = 1",            "/*[@@n_kids = 1]",        11);
    RUN_Q(idx1, "cmp @@n_attrib > 0",          "/*[@@n_attrib > 0]",      9, 10);
    RUN_Q(idx1, "cmp @@n_attrib >= 2",         "/*[@@n_attrib >= 2]",     10);
    RUN_Q(idx1, "cmp //@class @@n_attrib = 1", "//@class[@@n_attrib = 1]", 21);
    RUN_Q(idx1, "cmp @@nbytes >= 100",         "/*[@@nbytes >= 100]",     8, 15);
    RUN_Q(idx1, "cmp @@nbytes < 10",           "/*[@@nbytes < 10]",       1, 7, 10);

    RUN_Q(idx1, "cmp @@is_obj = 1",            "/*[@@is_obj = 1]",        9, 10);
    RUN_Q(idx1, "cmp @@is_s4 = 1",             "/*[@@is_s4 = 1]",         10);
    RUN_Q(idx1, "cmp plain INTSXP (not obj)",  "/*[@@type = 'INTSXP' and @@is_obj = 0]", 3);
    RUN_Q(idx1, "cmp S3 only (obj & !s4)",     "/*[@@is_obj = 1 and @@is_s4 = 0]",       9);
    RUN_Q(idx1, "cmp S4 only (obj & s4!=0)",   "/*[@@is_obj = 1 and @@is_s4 != 0]",      10);

    /* Non-terminal, compound (and/or precedence, mixed), and chained [][] comparisons */
    RUN_Q(idx1, "non-term @@is_s4=1/@a",       "/*[@@is_s4 = 1]/@a",                     20);
    RUN_Q(idx1, "non-term @@type/@class/@pkg", "/*[@@type = 'S4SXP']/@class/@package",   19);
    RUN_Q(idx1, "non-term @@n_kids>0/*",       "/*[@@n_kids > 0]/*",                     22);
    RUN_Q(idx1, "non-term S3/@class",          "/*[@@is_obj = 1 and @@is_s4 = 0]/@class", 18);
    RUN_Q(idx1, "non-term + term cmp",         "/*[@@is_obj = 1]/@class[@@n_attrib = 1]", 21);
    RUN_Q(idx1, "cmp or/and precedence (A|B&C)","/*[@@type = 'S4SXP' or @@type = 'INTSXP' and @@is_obj = 1]", 9, 10);
    RUN_Q(idx1, "cmp and/or precedence (A&B|C)","/*[@@type = 'INTSXP' and @@is_obj = 0 or @@type = 'S4SXP']", 3, 10);
    RUN_Q(idx1, "mixed exist and cmp",         "/*[@class and @@type = 'INTSXP']",       9);
    RUN_Q(idx1, "mixed pos or cmp",            "/*[1 or @@type = 'S4SXP']",              1, 10);
    RUN_Q(idx1, "mixed 3-term exist&cmp|cmp",  "/*[@class and @@n_attrib = 1 or @@n_kids > 0]", 9, 11);
    RUN_Q(idx1, "chained [][] cmp",            "/*[@@type = 'INTSXP'][@@is_obj = 0]",    3);
    RUN_Q(idx1, "chained [][] num cmp",        "/*[@@length >= 2][@@nbytes < 20]",       2, 3, 16, 17);
    RUN_Q(idx1, "chained [][] non-term/@a",    "/*[@@is_obj = 1][@@n_attrib >= 2]/@a",   20);
    RUN_Q(idx1, "chained [or][cmp]",           "/*[@@type = 'INTSXP' or @@type = 'S4SXP'][@@is_obj = 1]", 9, 10);

    /* Class interning & rdsi_lookup_elt_class */
    {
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
    }

    /* @@class predicates (inherits / !inherits semantics) */
    RUN_Q(idx1, "cmp @@class = 'k'",           "/*[@@class = 'k']",                       9);
    RUN_Q(idx1, "cmp @@class = 'S'",           "/*[@@class = 'S']",                       10);
    RUN_EMPTY(idx1, "cmp @@class = 'nope'",    "/*[@@class = 'nope']");
    RUN_Q(idx1, "cmp @@class != 'k' (incl no)", "/*[@@class != 'k']",                     1,2,3,4,5,6,7,8,10,11,12,13,14,15,16,17);
    RUN_Q(idx1, "cmp @class and @@class != 'k'","/*[@class and @@class != 'k']",           10);
    RUN_Q(idx1, "cmp @@class or @@class",      "/*[@@class = 'k' or @@class = 'S']",      9, 10);
    RUN_Q(idx1, "cmp non-term @@class/@a",     "/*[@@class = 'S']/@a",                    20);
    RUN_Q(idx1, "cmp non-term @@class/@pkg",   "/*[@@class = 'S']/@class/@package",       19);
    RUN_Q(idx1, "cmp root // @@class = 'k'",   "//*[@@class = 'k']",                      9);
    RUN_Q(idx1, "cmp chained [@@class][type]", "/*[@@class = 'S'][@@type = 'S4SXP']",     10);

    /* Chained positional brackets vs compound [pred and pos] */
    RUN_Q(idx1, "chained [@class][1]",         "/*[@class][1]",                           9);
    RUN_Q(idx1, "chained [@class][2]",         "/*[@class][2]",                           10);
    RUN_EMPTY(idx1, "chained [@class][3]",     "/*[@class][3]");
    RUN_Q(idx1, "chained [@class][1 or 2]",    "/*[@class][1 or 2]",                      9, 10);
    RUN_Q(idx1, "chained [@class][2]/@pkg",    "/*[@class][2]/@class/@package",           19);
    RUN_EMPTY(idx1, "compound [@class and 1]", "/*[@class and 1]");
    RUN_Q(idx1, "compound [@class and 9]",     "/*[@class and 9]",                        9);
    RUN_Q(idx1, "chained [INTSXP][1]",         "/*[@@type = 'INTSXP'][1]",                3);

    /* Top-level path union (|) on test.rds */
    RUN_Q(idx1, "union /int | /chr",           "/int | /chr",                             3, 6);
    RUN_Q(idx1, "union /int|/dbl|/chr",        "/int|/dbl|/chr",                          3, 4, 6);
    RUN_Q(idx1, "union dedup /int | /int",     "/int | /int",                             3);
    RUN_Q(idx1, "union dedup overlap",         "/s3 | /*[@@class = 'k'] | /int",          9, 3);
    RUN_Q(idx1, "union attrs & deep paths",    "/s4/@class/@package | /s3/@class",        19, 18);
    RUN_Q(idx1, "union quoted names",          "/'int' | /\"chr\"",                       3, 6);
    RUN_Q(idx1, "union // + pred + parent",    "//*[@@type = 'S4SXP'] | /s3/@class/..",   10, 9);
    RUN_Q(idx1, "union empty branch + match",  "/nonexistent | /int",                     3);
    RUN_EMPTY(idx1, "union both empty",        "/nope1 | /nope2");
    RUN_ERR(idx1, "ERR: union empty mid",      "/int | | /chr");
    RUN_ERR(idx1, "ERR: union leading space|", " | /int");
    RUN_ERR(idx1, "ERR: union trailing | sp",  "/int | ");
    RUN_Q(idx1, "root bare /",                 "/",                                       0);
    RUN_Q(idx1, "root bare / with spaces",     " / ",                                     0);
    RUN_Q(idx1, "union with bare /",           "/ | /int",                                0, 3);
    RUN_ERR(idx1, "ERR: trailing / after step", "/int/");
    RUN_ERR(idx1, "ERR: bare //",              "//");
    RUN_Q(idx1, "step alt /(int|chr)",         "/(int|chr)",                              3, 6);
    RUN_Q(idx1, "step alt spaces",             "/( int | chr )",                          3, 6);
    RUN_Q(idx1, "step alt + pos [2]",          "/(int|chr)[2]",                           6);
    RUN_Q(idx1, "step alt attrs",              "/s4/(@class|@a)",                         20, 21);
    RUN_Q(idx1, "step alt + top union",        "/(int|chr) | /s3",                        3, 6, 9);
    RUN_Q(idx1, "step alt quoted",             "/('int'|\"chr\")",                        3, 6);
    RUN_ERR(idx1, "ERR: step alt empty ()",    "/()");
    RUN_ERR(idx1, "ERR: step alt trailing |",  "/(int|)");
    RUN_ERR(idx1, "ERR: step alt double ||",   "/(int||chr)");
    RUN_ERR(idx1, "ERR: step alt nested ((",   "/((int|chr)|s3)");
    /* Parity coverage: @*, alt combos, NO_NAME non-pos, PARENT preds, double // */
    RUN_Q(idx1, "wildcard attr /s4/@*",        "/s4/@*",                                  20, 21);
    RUN_Q(idx1, "wildcard attr /s4/@*[2]",     "/s4/@*[2]",                               21);
    RUN_Q(idx1, "chained attr cmp+pos",        "/s4/@*[@@type = 'INTSXP'][1]",            20);
    RUN_Q(idx1, "wildcard attr desc //@*",     "//@*",                                    23, 18, 20, 21, 19);
    RUN_Q(idx1, "wildcard attr exist /*[@*]",  "/*[@*]",                                  9, 10);
    RUN_Q(idx1, "desc + alt //(s3|s4)",        "//(s3|s4)",                               9, 10);
    RUN_Q(idx1, "desc + alt //(@class|@a)",    "//(@class|@a)",                           18, 20, 21);
    RUN_Q(idx1, "non-root desc + alt",         "/s4//(@package|@a)",                      20, 19);
    RUN_Q(idx1, "non-term alt /(s3|s4)/@cls",  "/(s3|s4)/@class",                         18, 21);
    RUN_Q(idx1, "non-term alt -> alt attrs",   "/(s3|s4)/(@class|@a)",                    18, 20, 21);
    RUN_Q(idx1, "mixed child+attr alt",        "/(int|@names)",                           3, 23);
    RUN_Q(idx1, "dup option alt /(int|int)",   "/(int|int)",                              3);
    RUN_Q(idx1, "alt + exist pred",            "/(s3|s4)[@a]",                            10);
    RUN_Q(idx1, "alt + chained cmp+pos",       "/(int|chr|s3)[@@type = 'INTSXP'][2]",     9);
    RUN_Q(idx1, "NO_NAME non-pos /[@class]",   "/[@class]",                               9, 10);
    RUN_Q(idx1, "NO_NAME desc //[S4SXP]",      "//[@@type = 'S4SXP']",                    10);
    RUN_Q(idx1, "pred on PARENT //../[is_s4]", "//@class/..[@@is_s4 = 1]",                10);
    RUN_Q(idx1, "pred on PARENT + /@class",    "//@class/..[@@is_s4 = 1]/@class",         21);
    RUN_Q(idx1, "pred on PARENT /s4/@a/..",    "/s4/@a/..[@class]",                       10);
    RUN_Q(idx1, "double // //s4//@package",    "//s4//@package",                          19);
    RUN_Q(idx1, "double // cmp //@class",      "//*[@@is_obj = 1]//@class",               18, 21);
    RUN_Q(idx1, "double // + alt",             "//(s3|s4)//(@class|@package)",            18, 21, 19);
    RUN_Q(idx1, "double // //*//*",            "//*//*",                                  22);
    RUN_Q(idx1, "double // //*//@*",           "//*//@*",                                 18, 20, 21, 19);
    RUN_ERR(idx1, "ERR: union bad 2nd branch", "/int | /bad[");

    /* Expected failures — disallowed fields, types, and operators */
    RUN_ERR(idx1, "ERR: unknown @@ field",     "/*[@@bogus = 1]");
    RUN_ERR(idx1, "ERR: @@class > operator",   "/*[@@class > 'k']");
    RUN_ERR(idx1, "ERR: @@class num rhs",      "/*[@@class = 1]");
    RUN_ERR(idx1, "ERR: @class comparison",    "/*[@class = 'foo']");
    RUN_ERR(idx1, "ERR: single-@ @length cmp", "/*[@length = 2]");
    RUN_ERR(idx1, "ERR: bare child cmp",       "/*[int = 2]");
    RUN_ERR(idx1, "ERR: @@ as step name",      "/@@length");
    RUN_ERR(idx1, "ERR: @@ existence pred",    "/*[@@type]");
    RUN_ERR(idx1, "ERR: str > operator",       "/*[@@type > 'INTSXP']");
    RUN_ERR(idx1, "ERR: str <= operator",      "/*[@@type <= 'STRSXP']");
    RUN_ERR(idx1, "ERR: str field num rhs",    "/*[@@type = 13]");
    RUN_ERR(idx1, "ERR: @@type empty str",     "/*[@@type = '']");
    RUN_ERR(idx1, "ERR: num field str rhs",    "/*[@@length = 'foo']");
    RUN_ERR(idx1, "ERR: bool > operator",      "/*[@@is_s4 > 0]");
    RUN_ERR(idx1, "ERR: bool <= operator",     "/*[@@is_obj <= 1]");
    RUN_ERR(idx1, "ERR: bool str rhs",         "/*[@@is_s4 = 'true']");

    free_rdsi_index(idx1);
    free_rdsi_input(s1);

    /* --- 2. Queries on src/src_tests/data/grow_test.rds --- */
    rdsi_input_t *s2 = create_rdsi_stream("src/src_tests/data/grow_test.rds", raw, 0);
    rdsi_index_t *idx2 = build_rdsi_index(s2);
    if (!idx2 || idx2->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index src/src_tests/data/grow_test.rds\n");
        return 1;
    }

    RUN_Q(idx2, "child exist /*[first]",       "/*[first]",               1);
    RUN_Q(idx2, "exist + attr + step",         "/*[first]/second",        102);
    RUN_Q(idx2, "exist and 35th attr",         "/*[first and @custom_attr_35]", 1);
    RUN_Q(idx2, "step into 35th attr",         "/*[first]/@custom_attr_35", 138);
    RUN_Q(idx2, "mixed pos or exist",          "/*[2 or first]",          1, 2);
    RUN_Q(idx2, "100th named child",           "/element_name_100_pad",   100);

    /* Descendent (//) — root and non-root on grow_test.rds */
    RUN_Q(idx2, "root // deep child name",     "//second",                102);
    RUN_Q(idx2, "dedup chained //*//second",   "//*//second",             102);
    RUN_Q(idx2, "dedup chained //.//@names",   "//.//@names",             140, 139);
    RUN_Q(idx2, "root // deep @attr",          "//@custom_attr_35",       138);
    RUN_Q(idx2, "root // @names (2 depths)",   "//@names",                140, 139);
    RUN_Q(idx2, "root // *[first]",            "//*[first]",              1);
    RUN_Q(idx2, "root // *[first and @35]",    "//*[first and @custom_attr_35]", 1);
    RUN_Q(idx2, "root // *[2] (2 depths)",     "//*[2]",                  2, 102);
    RUN_Q(idx2, "root // [3] (2 depths)",      "//[3]",                   3, 103);
    RUN_Q(idx2, "non-root /elt1//second",      "/element_name_001_pad//second", 102);
    RUN_Q(idx2, "non-root /elt1//@attr35",     "/element_name_001_pad//@custom_attr_35", 138);
    RUN_Q(idx2, "non-root /*[first]//third",   "/*[first]//third",        103);
    RUN_Q(idx2, "non-root /*[first]//[2]",     "/*[first]//[2]",          102);
    RUN_Q(idx2, "non-root /*[@35]//@names",    "/*[@custom_attr_35]//@names", 139);
    RUN_Q(idx2, "non-root exist+attr+//+pos",  "/*[first and @custom_attr_35]//second[1]", 102);
    RUN_EMPTY(idx2, "non-root leaf //second",  "/element_name_002_pad//second");

    /* Comparison predicates on grow_test.rds */
    RUN_Q(idx2, "cmp n_kids=3 & n_attrib=36",  "/*[@@n_kids = 3 and @@n_attrib = 36]", 1);
    RUN_Q(idx2, "cmp non-root // + type&len",  "/*[first]//second[@@type = 'INTSXP' and @@length = 1]", 102);
    RUN_Q(idx2, "cmp n_kids -> //@attr nbytes","/*[@@n_kids = 3]//@custom_attr_35[@@nbytes = 12]", 138);
    RUN_Q(idx2, "cmp or n_kids=3 / n_attr>=36","/*[@@n_kids = 3 or @@n_attrib >= 36]", 1);
    RUN_Q(idx2, "chained cmp+exist non-term",  "/*[@@n_kids = 3][first]/second[@@length = 1]", 102);
    RUN_Q(idx2, "union grow child | attr",     "/*[first]/second | /*[first]/@custom_attr_35", 102, 138);
    RUN_Q(idx2, "union grow // | 100th kid",   "/*[first]//second | /element_name_100_pad",    102, 100);

    free_rdsi_index(idx2);
    free_rdsi_input(s2);

    /* --- 3. Queries on src/src_tests/data/test.RData --- */
    rdsi_input_t *s3 = create_rdsi_stream("src/src_tests/data/test.RData", raw, 0);
    rdsi_index_t *idx3 = build_rdsi_index(s3);
    if (!idx3 || idx3->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index src/src_tests/data/test.RData\n");
        return 1;
    }

    RUN_Q(idx3, "RData /a",                    "/a",                      4);
    RUN_Q(idx3, "RData /b",                    "/b",                      5);
    RUN_Q(idx3, "RData /b/x",                  "/b/x",                    1);
    RUN_Q(idx3, "RData /b/y",                  "/b/y",                    2);
    RUN_Q(idx3, "RData wildcard /*",           "/*",                      4, 5);
    RUN_Q(idx3, "RData // @@type = REALSXP",   "//*[@@type = 'REALSXP']", 1);
    RUN_Q(idx3, "RData union /a | /b/y",       "/a | /b/y",               4, 2);

    free_rdsi_index(idx3);
    free_rdsi_input(s3);

    /* --- 4. Queries on format v2 src/src_tests/data/test_v2.rds (incl. multi-class S3) --- */
    rdsi_input_t *s4 = create_rdsi_stream("src/src_tests/data/test_v2.rds", raw, 0);
    rdsi_index_t *idx4 = build_rdsi_index(s4);
    if (!idx4 || idx4->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index src/src_tests/data/test_v2.rds\n");
        return 1;
    }

    RUN_Q(idx4, "v2 /nested/val",              "/nested/val",             8);
    RUN_Q(idx4, "v2 @@class = 'v2cls'",        "/*[@@class = 'v2cls']",   4);
    RUN_Q(idx4, "v2 @@class = 'basecls'",      "/*[@@class = 'basecls']", 4);
    RUN_Q(idx4, "v2 @@class != 'basecls'",     "/*[@@class != 'basecls']", 1, 2, 3, 5);
    RUN_Q(idx4, "v2 union deep | @@class",     "/nested/val | /*[@@class = 'v2cls']", 8, 4);

    free_rdsi_index(idx4);
    free_rdsi_input(s4);

    /* --- 5. Unit tests for find_top_level_ors --- */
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
