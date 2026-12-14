#include <stdio.h>
#include <inttypes.h>
#include "../indexrds.h"
#include "../rdsipath.c"
#include "../accessrds.c"

rdsi_input_t *create_rdsi_stream(const char *filename, seek_mode file_type);
void free_rdsi_input(rdsi_input_t *stream);

static rdsi_return_t eval_path(rdsi_index_t *index, const char *path_str,
                               rdsi_traversal_step_t *out) {
    rdsipath_stream_t *p = rdsipath_stream_init(path_str);
    if (!p) return RDSI_MEM_ERR;
    if (rdsipath_parse(p) != 0) {
        rdsipath_free_stream(p);
        return RDSI_FORMAT_ERR;
    }

    rdsi_traversal_step_t cur = {0};
    rdsi_return_t err;
    RDSI_MAYBE_GROW(cur.cursor_table, cur.ncursors, cur.max_cursors, 1, 16, err);
    if (err != RDSI_SUCCESS) {
        rdsipath_free_stream(p);
        return err;
    }
    cur.cursor_table[0].index = index;
    cur.cursor_table[0].elt_pos = 0;
    cur.ncursors = 1;

    for (uint32_t s = 0; s < p->nsteps; s++) {
        rdsi_traversal_step_t next = {0};
        err = traverse_cursors(cur, p->step_table[s], *p, &next);
        free(cur.cursor_table);
        if (err != RDSI_SUCCESS) {
            free(next.cursor_table);
            rdsipath_free_stream(p);
            return err;
        }
        cur = next;
        if (cur.ncursors == 0) break;
    }

    rdsipath_free_stream(p);
    *out = cur;
    return RDSI_SUCCESS;
}

static int check_query(rdsi_index_t *index, const char *label, const char *path_str,
                       const uint32_t *exp_elts, uint32_t exp_n) {
    rdsi_traversal_step_t res = {0};
    rdsi_return_t err = eval_path(index, path_str, &res);
    int ok = (err == RDSI_SUCCESS && res.ncursors == exp_n);
    if (ok) {
        for (uint32_t i = 0; i < exp_n; i++) {
            if (res.cursor_table[i].elt_pos != exp_elts[i]) {
                ok = 0;
                break;
            }
        }
    }
    if (ok) {
        printf("[PASS] %-30s  \"%s\" -> %u match(es)\n", label, path_str, res.ncursors);
    } else {
        printf("[FAIL] %-30s  \"%s\" err=%d got %u [", label, path_str, (int)err, res.ncursors);
        for (uint32_t i = 0; i < res.ncursors; i++) {
            printf("%s%u", i ? "," : "", res.cursor_table[i].elt_pos);
        }
        printf("] exp %u [", exp_n);
        for (uint32_t i = 0; i < exp_n; i++) {
            printf("%s%u", i ? "," : "", exp_elts[i]);
        }
        printf("]\n");
    }
    free(res.cursor_table);
    return ok ? 0 : 1;
}

#define RUN_Q(idx, label, path, ...) do { \
    const uint32_t exp_[] = { __VA_ARGS__ }; \
    if (check_query((idx), (label), (path), exp_, (uint32_t)(sizeof(exp_)/sizeof(exp_[0]))) == 0) \
        passed++; else failed++; \
} while (0)

#define RUN_EMPTY(idx, label, path) do { \
    if (check_query((idx), (label), (path), NULL, 0) == 0) \
        passed++; else failed++; \
} while (0)

int main(void) {
    int passed = 0, failed = 0;

    /* --- 1. Queries on src/src_tests/data/test.rds --- */
    rdsi_input_t *s1 = create_rdsi_stream("src/src_tests/data/test.rds", raw);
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

    free_rdsi_index(idx1);
    free_rdsi_input(s1);

    /* --- 2. Queries on src/src_tests/data/grow_test.rds --- */
    rdsi_input_t *s2 = create_rdsi_stream("src/src_tests/data/grow_test.rds", raw);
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

    free_rdsi_index(idx2);
    free_rdsi_input(s2);

    printf("Access summary: %d passed, %d failed (total %d)\n", passed, failed, passed + failed);
    return failed ? 1 : 0;
}
