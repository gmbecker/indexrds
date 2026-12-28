#include <stdio.h>
#include <inttypes.h>
#include "../indexrds.h"
#include "tsv_reader.h"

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

int main(int argc, char **argv) {
    int verbose = 0;
    const char *tsv_path = "tests/test_data/rdsipath_cases.tsv";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            verbose = 1;
        } else {
            tsv_path = argv[i];
        }
    }

    FILE *fp = fopen(tsv_path, "r");
    if (!fp) {
        fprintf(stderr, "Failed to open %s\n", tsv_path);
        return 1;
    }

    int passed = 0, failed = 0;
    char line[4096];
    char *cols[16];
    int ncols;

    tsv_skip_header(fp, line, sizeof(line));
    while ((ncols = tsv_next_row(fp, line, sizeof(line), cols, 16)) > 0) {
        if (ncols < 5) {
            printf("[FAIL] malformed TSV row (ncols=%d)\n", ncols);
            failed++;
            continue;
        }
        const char *label = cols[0];
        const char *path = cols[1];
        const char *parse_ok_col = cols[2];
        if (strcmp(parse_ok_col, "-") == 0) {
            continue;
        }

        int expect_ok = (strcmp(parse_ok_col, "1") == 0);
        uint32_t expect_steps = expect_ok ? (uint32_t)strtoul(cols[3], NULL, 10) : 0;
        uint32_t expect_preds = expect_ok ? (uint32_t)strtoul(cols[4], NULL, 10) : 0;

        rdsipath_stream_t *s = rdsipath_stream_init(path);
        if (!s) {
            printf("[FAIL] %-28s  init returned NULL for \"%s\"\n", label, path);
            failed++;
            continue;
        }
        int ret = rdsipath_parse(s);
        int ok;
        if (expect_ok) {
            ok = (ret == 0 && s->curpos == s->max_pos &&
                  s->steps.n_used == expect_steps && s->preds.n_used == expect_preds);
        } else {
            ok = (ret != 0);
        }

        if (ok) {
            printf("[PASS] %-28s  \"%s\"\n", label, path);
            if (verbose && expect_ok) dump_parsed(s);
            passed++;
        } else {
            printf("[FAIL] %-28s  \"%s\"\n", label, path);
            printf("       ret=%d curpos=%" PRIu64 "/%" PRIu64 " steps=%u (exp %u) preds=%u (exp %u)\n",
                   ret, s->curpos, s->max_pos, s->steps.n_used, expect_steps, s->preds.n_used, expect_preds);
            if (expect_ok || s->steps.n_used > 0) dump_parsed(s);
            failed++;
        }
        rdsipath_free_stream(s);
    }

    fclose(fp);
    if (passed + failed == 0) {
        printf("[FAIL] no parse test cases loaded from %s\n", tsv_path);
        return 1;
    }
    printf("\nSummary: %d passed, %d failed (total %d)\n", passed, failed, passed + failed);
    return failed ? 1 : 0;
}
