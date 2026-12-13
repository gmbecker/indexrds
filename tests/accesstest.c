#include <stdio.h>
#include <inttypes.h>
#include "../src/indexrds.h"
#include "../src/rdsipath.c"
#include "../src/accessrds.c"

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

    /* --- 1. Queries on tests/data/test.rds --- */
    rdsi_input_t *s1 = create_rdsi_stream("tests/data/test.rds", raw);
    rdsi_index_t *idx1 = build_rdsi_index(s1);
    if (!idx1 || idx1->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index tests/data/test.rds\n");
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

    free_rdsi_index(idx1);
    free_rdsi_input(s1);

    /* --- 2. Queries on tests/data/grow_test.rds --- */
    rdsi_input_t *s2 = create_rdsi_stream("tests/data/grow_test.rds", raw);
    rdsi_index_t *idx2 = build_rdsi_index(s2);
    if (!idx2 || idx2->first_error.err_code != RDSI_SUCCESS) {
        fprintf(stderr, "Failed to index tests/data/grow_test.rds\n");
        return 1;
    }

    RUN_Q(idx2, "child exist /*[first]",       "/*[first]",               1);
    RUN_Q(idx2, "exist + attr + step",         "/*[first]/second",        102);
    RUN_Q(idx2, "exist and 35th attr",         "/*[first and @custom_attr_35]", 1);
    RUN_Q(idx2, "step into 35th attr",         "/*[first]/@custom_attr_35", 138);
    RUN_Q(idx2, "mixed pos or exist",          "/*[2 or first]",          1, 2);
    RUN_Q(idx2, "100th named child",           "/element_name_100_pad",   100);

    free_rdsi_index(idx2);
    free_rdsi_input(s2);

    printf("Access summary: %d passed, %d failed (total %d)\n", passed, failed, passed + failed);
    return failed ? 1 : 0;
}
