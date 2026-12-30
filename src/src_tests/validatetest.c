#include <stdio.h>
#include <inttypes.h>
#include <sys/stat.h>
#include "../indexrds.h"

static uint64_t get_file_size(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return UINT64_MAX;
    return (uint64_t)st.st_size;
}

static int check_valid_file(const char *path) {
    uint64_t fsize = get_file_size(path);
    rdsi_input_t *stream = create_rdsi_stream(path, raw, 0);
    if (!stream) {
        printf("[FAIL] could not open %s\n", path);
        return 1;
    }
    rdsi_index_t *idx = build_rdsi_index(stream);
    char err[256] = {0};
    rdsi_return_t rc = rdsi_validate_index(idx, fsize, err, sizeof(err));
    if (rc == RDSI_SUCCESS) {
        printf("[PASS] validate %-28s (all invariants ok)\n", path);
    } else {
        printf("[FAIL] validate %-28s: %s\n", path, err);
    }
    free_rdsi_index(idx);
    free_rdsi_input(stream);
    return rc == RDSI_SUCCESS ? 0 : 1;
}

/* Helper macro to mutate an index field, verify validator rejects it, and restore */
#define TEST_MUTATION(label, setup_stmt, restore_stmt) do { \
    setup_stmt; \
    char err[256] = {0}; \
    rdsi_return_t rc = rdsi_validate_index(idx, fsize, err, sizeof(err)); \
    restore_stmt; \
    if (rc != RDSI_SUCCESS) { \
        printf("[PASS] reject %-32s (%s)\n", (label), err); \
        passed++; \
    } else { \
        printf("[FAIL] reject %-32s (validator falsely accepted!)\n", (label)); \
        failed++; \
    } \
} while (0)

int main(void) {
    int passed = 0, failed = 0;

    /* 1. Validate real indexed files */
    const char *files[] = {
        "tests/test_data/test.rds",
        "tests/test_data/grow_test.rds",
        "tests/test_data/str_dedup_test.rds",
        "tests/test_data/test.RData",
        "tests/test_data/test_v2.rds",
        "tests/test_data/test_v2.RData"
    };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        if (check_valid_file(files[i]) == 0) passed++;
        else failed++;
    }

    /* 2. Inject synthetic corruptions into a valid in-memory index (simulating bad .rdsi load) */
    const char *base_path = "tests/test_data/test.rds";
    uint64_t fsize = get_file_size(base_path);
    rdsi_input_t *stream = create_rdsi_stream(base_path, raw, 0);
    rdsi_index_t *idx = build_rdsi_index(stream);
    if (!idx) {
        printf("[FAIL] failed to build base index for mutation tests\n");
        free_rdsi_input(stream);
        return 1;
    }

    uint32_t saved_u32;
    offset saved_off;

    TEST_MUTATION("attr_tag_ref_idx > n_refs",
        { saved_u32 = idx->elt_table.elt_table[18].attr_tag_ref_idx;
          idx->elt_table.elt_table[18].attr_tag_ref_idx = idx->ref_table.extent.n_used + 1; },
        { idx->elt_table.elt_table[18].attr_tag_ref_idx = saved_u32; });

    TEST_MUTATION("attr_tag_ref_idx == 0",
        { saved_u32 = idx->elt_table.elt_table[18].attr_tag_ref_idx;
          idx->elt_table.elt_table[18].attr_tag_ref_idx = 0; },
        { idx->elt_table.elt_table[18].attr_tag_ref_idx = saved_u32; });

    TEST_MUTATION("attr_tag_ref_idx non-SYMSXP",
        { saved_u32 = idx->elt_table.elt_table[18].attr_tag_ref_idx;
          idx->elt_table.elt_table[18].attr_tag_ref_idx = 8; /* ENVSXP in test.rds */ },
        { idx->elt_table.elt_table[18].attr_tag_ref_idx = saved_u32; });

    TEST_MUTATION("parent_idx >= n_elts",
        { saved_u32 = idx->elt_table.elt_table[1].parent_idx;
          idx->elt_table.elt_table[1].parent_idx = idx->elt_table.extent.n_used; },
        { idx->elt_table.elt_table[1].parent_idx = saved_u32; });

    TEST_MUTATION("child parent_idx mismatch",
        { saved_u32 = idx->elt_table.elt_table[22].parent_idx;
          idx->elt_table.elt_table[22].parent_idx = 0; /* should be 11 */ },
        { idx->elt_table.elt_table[22].parent_idx = saved_u32; });

    TEST_MUTATION("first_elt_idx + n_kids > n_elts",
        { saved_u32 = idx->elt_table.elt_table[0].n_kids;
          idx->elt_table.elt_table[0].n_kids = idx->elt_table.extent.n_used; },
        { idx->elt_table.elt_table[0].n_kids = saved_u32; });

    TEST_MUTATION("first_names_idx + n_kids > n_names",
        { saved_u32 = idx->elt_table.elt_table[0].first_names_idx;
          idx->elt_table.elt_table[0].first_names_idx = idx->name_table.extent.n_used; },
        { idx->elt_table.elt_table[0].first_names_idx = saved_u32; });

    TEST_MUTATION("body_end_voffset > file_size",
        { saved_off = idx->elt_table.elt_table[0].body_end_voffset;
          idx->elt_table.elt_table[0].body_end_voffset = fsize + 1; },
        { idx->elt_table.elt_table[0].body_end_voffset = saved_off; });

    TEST_MUTATION("name string_pool out of bounds",
        { saved_off = idx->name_table.name_table[0].str_offset;
          idx->name_table.name_table[0].str_offset = (offset)idx->string_pool.pool_nbytes; },
        { idx->name_table.name_table[0].str_offset = saved_off; });

    TEST_MUTATION("overlapping child/attr block",
        { saved_u32 = idx->elt_table.elt_table[0].first_attr_elt_idx;
          idx->elt_table.elt_table[0].first_attr_elt_idx = 1; /* overlaps elt[0]'s kids [1..17] */ },
        { idx->elt_table.elt_table[0].first_attr_elt_idx = saved_u32; });

    TEST_MUTATION("orphan elt_table row",
        { saved_u32 = idx->elt_table.elt_table[10].n_attrib;
          idx->elt_table.elt_table[10].n_attrib = 1; /* leaves elt[21] orphaned */ },
        { idx->elt_table.elt_table[10].n_attrib = saved_u32; });

    TEST_MUTATION("non-monotonic child voffset",
        { saved_off = idx->elt_table.elt_table[2].start_voffset;
          idx->elt_table.elt_table[2].start_voffset = idx->elt_table.elt_table[1].start_voffset; },
        { idx->elt_table.elt_table[2].start_voffset = saved_off; });

    TEST_MUTATION("orphan name_table row",
        { saved_u32 = idx->elt_table.elt_table[0].first_names_idx;
          idx->elt_table.elt_table[0].first_names_idx = RDSI_NO_IDX; /* leaves all 17 names orphaned */ },
        { idx->elt_table.elt_table[0].first_names_idx = saved_u32; });

    free_rdsi_index(idx);
    free_rdsi_input(stream);

    printf("Validator summary: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
