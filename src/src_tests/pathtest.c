#include <stdio.h>
#include <inttypes.h>
#include "../indexrds.h"

static const char *axis_str(rdsipath_axis_t a) {
    switch (a) {
        case CHILD:      return "/";
        case DESCENDENT: return "//";
        default:         return "?";
    }
}

static const char *name_type_str(const rdsipath_name_t *n) {
    switch (n->type) {
        case RDSI_NAME:
            if (n->num_ats == 0) return n->quote_char ? "QUOTED" : "BARE";
            if (n->num_ats == 1) return n->quote_char ? "ATED_QUOTED" : "ATED";
            if (n->num_ats == 2) return n->quote_char ? "DBL_ATED_QUOTED" : "DBL_ATED";
            return "BAD";
        case RDSI_WILDCARD: return "WILDCARD";
        case RDSI_PARENT:   return "PARENT";
        case RDSI_HERE:     return "HERE";
        case RDSI_NO_NAME:  return "NO_NAME";
        default:            return "BAD";
    }
}

static const char *op_str(rdsipath_pred_type_t op) {
    switch (op) {
        case PATHEQUAL:   return "=";
        case PATHNEQUAL:  return "!=";
        case PATHGRTHAN:  return ">";
        case PATHLTHAN:   return "<";
        case PATHGEQTHAN: return ">=";
        case PATHLEQTHAN: return "<=";
        case PATHPOS:     return "POS";
        case PATHEXIST:   return "EXIST";
        default:          return "?";
    }
}

static const char *chain_str(rdsipath_chain_type_t c) {
    switch (c) {
        case NO_CHAIN: return "NONE";
        case PATHAND:  return "AND";
        case PATHOR:   return "OR";
        default:       return "?";
    }
}

static void dump_parsed(const rdsipath_stream_t *s) {
    for (uint32_t i = 0; i < s->steps.n_used; i++) {
        rdsipath_step_t *st = &s->step_table[i];
        printf("    step[%u]: axis=%s name=", i, axis_str(st->axis));
        if (st->n_names > 1) printf("(");
        for (uint32_t k = 0; k < st->n_names; k++) {
            rdsipath_name_t *nm = &s->name_table[st->first_name_offset + k];
            if (k > 0) printf("|");
            printf("%s", name_type_str(nm));
            if (nm->type == RDSI_NAME) {
                printf("(\"%.*s\")", (int)nm->len, s->stream + nm->start);
            }
        }
        if (st->n_names > 1) printf(")");
        printf(" preds=%u\n", st->n_predicates);
        for (uint32_t j = 0; j < st->n_predicates; j++) {
            rdsipath_predicate_t *p = &s->pred_table[st->first_pred_offset + j];
            printf("      pred[%u]: chain=%s lhs=%s", j, chain_str(p->chain_op), name_type_str(&p->lhs));
            if (p->lhs.type != RDSI_NO_NAME && p->lhs.start != UINT64_MAX) {
                printf("(\"%.*s\")", (int)p->lhs.len, s->stream + p->lhs.start);
            }
            printf(" op=%s", op_str(p->op));
            if (p->rhs.type == STRINGVAL) {
                printf(" rhs=STR(\"%.*s\")", (int)p->rhs.len, s->stream + p->rhs.start);
            } else if (p->rhs.type == NUMVAL) {
                printf(" rhs=NUM(%" PRId64 ")", p->rhs.num_val);
            }
            printf("\n");
        }
    }
}

typedef struct {
    const char *label;
    const char *path;
    int expect_ok;
    uint32_t expect_steps;
    uint32_t expect_preds;
} test_case_t;

int main(int argc, char **argv) {
    int verbose = (argc > 1 && strcmp(argv[1], "-v") == 0);
    test_case_t cases[] = {
        /* Valid cases */
        {"simple child path",          "/a/b/c",                                                  1, 3, 0},
        {"R dot/underscore names",     "/df/Sepal.Length/.hidden/..1",                            1, 4, 0},
        {"descendant + wildcard",      "//results/*",                                             1, 2, 0},
        {"parent and here",            "/a/b/.././c",                                             1, 5, 0},
        {"quoted names + empty",       "/'my list'/\"col 1\"/\"\"",                               1, 3, 0},
        {"quoted special chars",       "/'a-b'/\"x:y/z\"/'100% (ok)'",                            1, 3, 0},
        {"quoted opposite quote",      "/\"don't\"/'say \"hi\"'",                                 1, 2, 0},
        {"quoted pipe & brackets",     "/'a|b'/\"c[1]\"/@'d(e)'",                                 1, 3, 0},
        {"quoted special exist pred",  "/*['a-b' and @\"x:y\"]",                                  1, 1, 2},
        {"at-ed bare and quoted",      "/tbl/@children/@'my slot'",                               1, 3, 0},
        {"positional + chained []",    "/a[2]/b[1][10]",                                          1, 2, 3},
        {"existence predicates",       "//df[col3]['my col'][@class][@'my attr']",                1, 1, 4},
        {"R attr named @length",       "/a/@length[1]",                                           1, 2, 1},
        {"R attr @length exist",       "/a[@length]",                                             1, 1, 1},
        {"eq single-quoted str",       "//*[@@type = 'REALSXP']",                                 1, 1, 1},
        {"eq-eq double-quoted str",    "//*[@@type == \"INTSXP\"]",                               1, 1, 1},
        {"neq int",                    "//*[@@length != 0]",                                      1, 1, 1},
        {"gt / gte / lt / lte",        "//*[@@length > 10][@@length >= 10][@@length < 50][@@length <= 50]", 1, 1, 4},
        {"and chain",                  "//*[@@type = 'REALSXP' and @@length > 100]",              1, 1, 2},
        {"or + and chain",             "//df[col3 or @@length <= 10 and @@type != 'NILSXP']",     1, 1, 3},
        {"predicate-only step",        "//[@@length = 5]",                                        1, 1, 1},
        {"whitespace tolerance",       "/ a / b [ @@length >= 10 and @@type = 'VECSXP' ]",        1, 2, 2},
        {"negative int rhs",           "//*[@@length = -42]",                                     1, 1, 1},
        {"int64 rhs > 2^32",           "//*[@@length > 5000000000]",                              1, 1, 1},
        {"all comparable @@ fields",   "//*[@@n_kids >= 1 and @@n_attrib > 0 and @@nbytes <= 1024 and @@is_obj = 1 and @@is_s4 == 0]", 1, 1, 5},
        {"compact cmp at eof",         "/a[@@n_kids=1]",                                          1, 1, 1},
        {"quoted comparable @@",       "/a[@@'n_attrib' >= 2]",                                   1, 1, 1},
        {"step_table growth (10)",     "/s1/s2/s3/s4/s5/s6/s7/s8/s9/s10",                         1, 10, 0},
        {"pred_table growth (10)",     "/a[1][2][3][4][5][6][7][8][9][10]",                       1, 1, 10},

        /* Invalid cases */
        {"ERR: @@ as child name",      "/a/@@length",                                             0, 0, 0},
        {"ERR: @@ child + pos pred",   "/a/@@length[1]",                                          0, 0, 0},
        {"ERR: @@ existence pred",     "//*[@@type]",                                             0, 0, 0},
        {"ERR: unknown @@ field",      "//*[@@val = -42]",                                        0, 0, 0},
        {"ERR: triple @@@ field",      "//*[@@@length = 1]",                                      0, 0, 0},
        {"ERR: single-@ @length cmp",  "//*[@length = 5]",                                        0, 0, 0},
        {"ERR: non-comparable @val",   "//*[@val = -42]",                                         0, 0, 0},
        {"ERR: non-comparable @class", "//*[@class = 'data.frame']",                              0, 0, 0},
        {"ERR: non-cmp quoted @attr",  "//*[@'my attr' = 1]",                                     0, 0, 0},
        {"ERR: non-@ child cmp",       "//*[col1 = 5]",                                           0, 0, 0},
        {"ERR: non-@ quoted child cmp","//*['my col' = 5]",                                       0, 0, 0},
        {"ERR: no leading axis",       "a/b",                                                     0, 0, 0},
        {"ERR: trailing slash",        "/a/",                                                     0, 0, 0},
        {"ERR: unclosed quote",        "/'foo",                                                   0, 0, 0},
        {"ERR: mismatched quote",      "/\"foo'",                                                 0, 0, 0},
        {"ERR: bare trailing @",       "/@",                                                      0, 0, 0},
        {"ERR: empty @ before [",      "/@[1]",                                                   0, 0, 0},
        {"ERR: unclosed bracket",      "/a[1",                                                    0, 0, 0},
        {"ERR: empty bracket",         "/a[]",                                                    0, 0, 0},
        {"ERR: missing rhs",           "/a[@@length =]",                                          0, 0, 0},
        {"ERR: bad operator",          "/a[@@length ~= 5]",                                       0, 0, 0},
        {"ERR: unclosed rhs quote",    "/a[@@type = 'REALSXP]",                                   0, 0, 0},
        {"ERR: dangling and",          "/a[@@length > 5 and]",                                    0, 0, 0},
        {"ERR: unquoted str rhs",      "/a[@@type = REALSXP]",                                    0, 0, 0},
        {"ERR: trailing garbage",      "/a[1]foo",                                                0, 0, 0},
        /* Step-level (a|b) name alternation */
        {"step alt basic",             "/(a|b)",                                                  1, 1, 0},
        {"step alt 3-way + spaces",    "/( a | b | c )/d",                                        1, 2, 0},
        {"step alt quoted + pipe",     "/('a|b'|\"c d\")/e",                                      1, 2, 0},
        {"step alt attrs",             "/s4/(@class|@a)",                                         1, 2, 0},
        {"step alt mixed child+attr",  "/(a|@class)",                                             1, 1, 0},
        {"step alt + pred",            "/(a|b)[2]",                                               1, 1, 1},
        {"step alt single",            "/(a)",                                                    1, 1, 0},
        {"ERR: empty alt parens",      "/()",                                                     0, 0, 0},
        {"ERR: alt trailing |",        "/(a|)",                                                   0, 0, 0},
        {"ERR: alt leading |",         "/(|a)",                                                   0, 0, 0},
        {"ERR: alt double ||",         "/(a||b)",                                                 0, 0, 0},
        {"ERR: alt unclosed (",        "/(a|b",                                                   0, 0, 0},
        {"ERR: alt @@ in parens",      "/(@@length|a)",                                           0, 0, 0},
        {"ERR: alt nested ((",         "/((a|b)|c)",                                              0, 0, 0},
        /* Parity coverage: root /, @*, double //, .. preds, NO_NAME non-pos, alt combos */
        {"root bare /",                "/",                                                       1, 1, 0},
        {"root bare / with spaces",    " / ",                                                     1, 1, 0},
        {"wildcard attr /s4/@*",       "/s4/@*",                                                  1, 2, 0},
        {"wildcard attr pos /s4/@*[2]","/s4/@*[2]",                                               1, 2, 1},
        {"wildcard attr desc //@*",    "//@*",                                                    1, 1, 0},
        {"wildcard attr exist /*[@*]", "/*[@*]",                                                  1, 1, 1},
        {"chained attr cmp+pos",       "/s4/@*[@@type = 'INTSXP'][1]",                            1, 2, 2},
        {"desc + alt //(@class|@a)",   "//(@class|@a)",                                           1, 1, 0},
        {"double // path",             "//*[@@is_obj = 1]//@class",                               1, 2, 1},
        {"double // + alt",            "//(s3|s4)//(@class|@package)",                            1, 2, 0},
        {"pred on PARENT",             "//@class/..[@@is_s4 = 1]",                                1, 2, 1},
        {"pred on PARENT + step",      "//@class/..[@@is_s4 = 1]/@class",                         1, 3, 1},
        {"NO_NAME non-pos pred",       "/[@class]",                                               1, 1, 1},
        {"alt + chained cmp+pos",      "/(a|b|c)[@@type = 'INTSXP'][2]",                          1, 1, 2},
        {"HERE with pred",             "/.[@names]",                                              1, 1, 1},
        {"NO_NAME pos /[3]",           "/[3]",                                                    1, 1, 1},
        {"@@class cmp + or",           "/*[@@class = 'k' or @@class != 'S']",                     1, 1, 2},
        {"non-term chained [][]/step", "/*[@class][2]/@class/@package",                           1, 3, 2},
        {"pos in or pred",             "/*[@class][1 or 2]",                                      1, 1, 3},
        {"mixed pos or cmp",           "/*[1 or @@type = 'S4SXP']",                               1, 1, 2},
        {"chained [or][cmp]",          "/*[@@type = 'INTSXP' or @@type = 'S4SXP'][@@is_obj = 1]", 1, 1, 3},
        {"non-term / pred + //",       "/*[@class]//@package",                                    1, 2, 1},
        {"consecutive step alts",      "/(s3|s4)/(@class|@a)",                                    1, 2, 0},
        {"double // with HERE",        "//.//@package",                                           1, 2, 0},
        {"ERR: bare //",               "//",                                                      0, 0, 0},
    };

    size_t n = sizeof(cases) / sizeof(cases[0]);
    int passed = 0, failed = 0;

    for (size_t i = 0; i < n; i++) {
        test_case_t *tc = &cases[i];
        rdsipath_stream_t *s = rdsipath_stream_init(tc->path);
        if (!s) {
            printf("[FAIL] %-28s  init returned NULL for \"%s\"\n", tc->label, tc->path);
            failed++;
            continue;
        }
        int ret = rdsipath_parse(s);
        int ok;
        if (tc->expect_ok) {
            ok = (ret == 0 && s->curpos == s->max_pos &&
                  s->steps.n_used == tc->expect_steps && s->preds.n_used == tc->expect_preds);
        } else {
            ok = (ret != 0);
        }

        if (ok) {
            printf("[PASS] %-28s  \"%s\"\n", tc->label, tc->path);
            if (verbose && tc->expect_ok) dump_parsed(s);
            passed++;
        } else {
            printf("[FAIL] %-28s  \"%s\"\n", tc->label, tc->path);
            printf("       ret=%d curpos=%" PRIu64 "/%" PRIu64 " steps=%u (exp %u) preds=%u (exp %u)\n",
                   ret, s->curpos, s->max_pos, s->steps.n_used, tc->expect_steps, s->preds.n_used, tc->expect_preds);
            if (tc->expect_ok || s->steps.n_used > 0) dump_parsed(s);
            failed++;
        }
        rdsipath_free_stream(s);
    }

    printf("\nSummary: %d passed, %d failed (total %zu)\n", passed, failed, n);
    return failed ? 1 : 0;
}
