#include <stdio.h>
#include <inttypes.h>
#include <signal.h>
#include <execinfo.h>
#include <unistd.h>
#include "../indexrds.h"

static void crash_handler(int sig) {
    void *bt[32];
    int n = backtrace(bt, 32);
    fprintf(stderr, "Caught signal %d:\n", sig);
    backtrace_symbols_fd(bt, n, STDERR_FILENO);
    _exit(128 + sig);
}

rdsi_input_t *create_rdsi_stream(const char *filename, seek_mode_t file_type, offset zran_span);
void free_rdsi_input(rdsi_input_t *stream);

static const char *sxp_label(uint32_t sxp) {
    switch (sxp) {
        case NILSXP:            return "NILSXP";
        case SYMSXP:            return "SYMSXP";
        case LISTSXP:           return "LISTSXP";
        case CLOSXP:            return "CLOSXP";
        case ENVSXP:            return "ENVSXP";
        case PROMSXP:           return "PROMSXP";
        case LANGSXP:           return "LANGSXP";
        case SPECIALSXP:        return "SPECIALSXP";
        case BUILTINSXP:        return "BUILTINSXP";
        case CHARSXP:           return "CHARSXP";
        case LGLSXP:            return "LGLSXP";
        case INTSXP:            return "INTSXP";
        case REALSXP:           return "REALSXP";
        case CPLXSXP:           return "CPLXSXP";
        case STRSXP:            return "STRSXP";
        case DOTSXP:            return "DOTSXP";
        case VECSXP:            return "VECSXP";
        case EXPRSXP:           return "EXPRSXP";
        case BCODESXP:          return "BCODESXP";
        case EXTPTRSXP:         return "EXTPTRSXP";
        case WEAKREFSXP:        return "WEAKREFSXP";
        case RAWSXP:            return "RAWSXP";
        case S4SXP:             return "S4SXP";
        case REFSXP:            return "REFSXP";
        case NILVALUE_SXP:      return "NILVALUE_SXP";
        case GLOBALENV_SXP:     return "GLOBALENV_SXP";
        case UNBOUNDVALUE_SXP:  return "UNBOUNDVALUE_SXP";
        case MISSINGARG_SXP:    return "MISSINGARG_SXP";
        case BASENAMESPACE_SXP: return "BASENAMESPACE_SXP";
        case NAMESPACESXP:      return "NAMESPACESXP";
        case PACKAGESXP:        return "PACKAGESXP";
        case PERSISTSXP:        return "PERSISTSXP";
        case EMPTYENV_SXP:      return "EMPTYENV_SXP";
        case BASEENV_SXP:       return "BASEENV_SXP";
        case ALTREP_SXP:        return "ALTREP_SXP";
        default:                return "UNKNOWN";
    }
}

int main(int argc, char **argv) {
    signal(SIGSEGV, crash_handler);
    signal(SIGBUS, crash_handler);
    const char *path = (argc > 1) ? argv[1] : "tests/test_data/test.rds";

    rdsi_input_t *stream = create_rdsi_stream(path, raw, 0);
    if (!stream) {
        fprintf(stderr, "Failed to open stream for %s\n", path);
        return 1;
    }

    rdsi_index_t *index = build_rdsi_index(stream);
    if (!index) {
        fprintf(stderr, "build_rdsi_index returned NULL (allocation failure)\n");
        free_rdsi_input(stream);
        return 1;
    }

    offset end_pos = stream->position(stream);

    printf("=== Header ===\n");
    printf("file:               %s\n", path);
    printf("serial_mode:        %c\n", (char)index->header.serial_mode);
    printf("serial_format_vers: %d\n", index->header.serial_format_vers);
    printf("encod_str:          %s (%d bytes)\n",
           index->header.encod_str ? (const char *)index->header.encod_str : "(none)",
           index->header.encod_str_bytes);
    printf("data_start_voffset: %" PRIu64 "\n", index->header.data_start_voffset);
    printf("target_size:        %" PRIu64 "\n", index->header.target_size);
    printf("stream end_pos:     %" PRIu64 " (%s)\n", end_pos,
           end_pos == index->header.target_size ? "EXACT EOF MATCH" : "MISMATCH!");

    printf("\n=== Status ===\n");
    printf("first_error.code:   %d\n", (int)index->first_error.err_code);
    printf("first_error.code type: %s\n", rdsi_strerror(index->first_error.err_code));
    if (index->first_error.err_code != RDSI_SUCCESS) {
        printf("first_error.offset: %" PRIu64 "\n", index->first_error.fail_voffset);
        printf("first_error.msg:    %s\n", index->first_error.msg);
    }

    printf("\n=== Summary ===\n");
    printf("sizeof(elt_row):    %zu bytes\n", sizeof(rdsi_elt_row_t));
    printf("n_elts:             %" PRIu32 "\n", index->elt_table.extent.n_used);
    printf("n_refs:             %" PRIu32 "\n", index->ref_table.extent.n_used);
    printf("n_names:            %" PRIu32 "\n", index->name_table.extent.n_used);
    printf("pool_nbytes:        %" PRId64 "\n", index->string_pool.pool_nbytes);
    printf("names_ref_idx:      %" PRIu32 "\n", index->names_ref_idx);

    printf("\n=== Element Table (%" PRIu32 " rows) ===\n", index->elt_table.extent.n_used);
    for (uint32_t i = 0; i < index->elt_table.extent.n_used; i++) {
        rdsi_elt_row_t *r = &index->elt_table.elt_table[i];
        uint32_t sxp = r->packed_flags & 0xFFu;
        printf("[%2" PRIu32 "] %-16s len=%-4" PRId64 " kids=%-4" PRIu32 " voff=[%" PRIu64 ", %" PRIu64 ")",
               i, sxp_label(sxp), r->length, r->n_kids,
               r->start_voffset, r->body_end_voffset);
        if (r->attrib_end_voffset != UINT64_MAX) {
            printf(" attr_end=%" PRIu64, r->attrib_end_voffset);
        }
        if (r->first_attr_elt_idx != RDSI_NO_IDX) {
            printf(" attrs=%" PRIu32 "(%" PRIu32 ")", r->first_attr_elt_idx, r->n_attrib);
        }
        if (rdsi_valid_idx_1base(r->attr_tag_ref_idx, index->ref_table.extent.n_used)) {
            rdsi_ref_row_t *tag_rf = &index->ref_table.ref_table[r->attr_tag_ref_idx - 1];
            if (rdsi_valid_pool_slice(tag_rf->str_pool_offset, tag_rf->str_nbytes,
                                   index->string_pool.pool_nbytes)) {
                printf(" @%.*s", (int)tag_rf->str_nbytes,
                       (const char *)(index->string_pool.pool + tag_rf->str_pool_offset));
            } else {
                printf(" @ref%" PRIu32, r->attr_tag_ref_idx);
            }
        }
        if (r->first_names_idx != RDSI_NO_IDX) {
            bool is_class = (index->class_ref_idx != RDSI_NO_IDX &&
                             r->attr_tag_ref_idx == index->class_ref_idx &&
                             sxp == STRSXP);
            printf(is_class ? " class_idx=%" PRIu32 : " names_idx=%" PRIu32,
                   r->first_names_idx);
        }
        if (r->first_elt_idx != RDSI_NO_IDX) {
            printf(" first_kid=%" PRIu32, r->first_elt_idx);
        }
        if (r->parent_idx != RDSI_NO_IDX) {
            printf(" parent=%" PRIu32, r->parent_idx);
        }
        printf("\n");
    }

    printf("\n=== Ref Table (%" PRIu32 " rows) ===\n", index->ref_table.extent.n_used);
    for (uint32_t i = 0; i < index->ref_table.extent.n_used; i++) {
        rdsi_ref_row_t *rf = &index->ref_table.ref_table[i];
        printf("[%2" PRIu32 "] ref_idx=%" PRIu32 " kind=%u voff=%" PRIu64,
               i, i + 1, (unsigned)rf->ref_kind, rf->ref_voffset);
        if (rdsi_valid_pool_slice(rf->str_pool_offset, rf->str_nbytes,
                               index->string_pool.pool_nbytes)) {
            printf(" str=\"%.*s\"", (int)rf->str_nbytes,
                   (const char *)(index->string_pool.pool + rf->str_pool_offset));
        }
        printf("\n");
    }

    printf("\n=== Name Table (%" PRIu32 " rows) ===\n", index->name_table.extent.n_used);
    for (uint32_t i = 0; i < index->name_table.extent.n_used; i++) {
        rdsi_name_row_t *nm = &index->name_table.name_table[i];
        if (rdsi_valid_pool_slice(nm->str_offset, nm->str_nbytes,
                               index->string_pool.pool_nbytes)) {
            printf("[%2" PRIu32 "] \"%.*s\" (off=%" PRIu64 ", len=%" PRId32 ")\n",
                   i, (int)nm->str_nbytes,
                   (const char *)(index->string_pool.pool + nm->str_offset),
                   nm->str_offset, nm->str_nbytes);
        } else {
            printf("[%2" PRIu32 "] <empty/NA> (len=%" PRId32 ")\n", i, nm->str_nbytes);
        }
    }

    int exit_code = (index->first_error.err_code == RDSI_SUCCESS &&
                     (index->header.seek_mode != raw ||
                      end_pos == index->header.target_size)) ? 0 : 1;


    free_rdsi_index(index);
    free_rdsi_input(stream);
    return exit_code;
}
