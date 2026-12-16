#include <stdio.h>
#include <inttypes.h>
#include <sys/stat.h>
#include "../indexrds.h"

rdsi_input_t *create_rdsi_stream(const char *filename, seek_mode_t file_type);
void free_rdsi_input(rdsi_input_t *stream);

/*
 * Exhaustively validate every structural invariant of an in-memory rdsi_index_t
 * against the target file size:
 *  - table counts vs capacities
 *  - every ref_table row (1-based ref_index, voffset in file, string_pool bounds)
 *  - every name_table row (string_pool bounds)
 *  - every elt_table row (payload/attrib/first_elt voffsets in file, parent_idx,
 *    children/attribute/names ranges, back-pointer parent_idx consistency,
 *    ref_row_idx and attr_tag_ref_idx bounds + SYMSXP kind)
 * Returns 0 on valid index, non-zero with reason in err_msg on any violation.
 */
static int rdsi_validate_index(const rdsi_index_t *index, uint64_t file_size,
                               char *err_msg, size_t err_msg_size) {
    if (!index) {
        snprintf(err_msg, err_msg_size, "index is NULL");
        return 1;
    }
    if (index->first_error.err_code != RDSI_SUCCESS) {
        snprintf(err_msg, err_msg_size, "index has non-zero first_error (%d: %s)",
                 (int)index->first_error.err_code, index->first_error.msg);
        return 1;
    }
    if (index->header.data_start_voffset > file_size) {
        snprintf(err_msg, err_msg_size, "data_start_voffset %" PRIu64 " > file_size %" PRIu64,
                 index->header.data_start_voffset, file_size);
        return 1;
    }
    uint64_t expected_hdr_len = index->header.data_start_voffset -
                                (index->header.serial_type == rda ? 5u : 0u);
    if (!index->header.raw_header ||
        index->header.raw_header_nbytes != expected_hdr_len ||
        index->header.raw_header_nbytes < 14 ||
        index->header.raw_header[0] != (uint8_t)index->header.serial_mode ||
        index->header.raw_header[1] != '\n') {
        snprintf(err_msg, err_msg_size, "invalid raw_header (nbytes=%" PRIu32 ", expected=%" PRIu64 ")",
                 index->header.raw_header_nbytes, expected_hdr_len);
        return 1;
    }
    if (index->header.target_size != file_size) {
        snprintf(err_msg, err_msg_size, "header.target_size %" PRIu64 " != file_size %" PRIu64,
                 index->header.target_size, file_size);
        return 1;
    }
    if (index->elt_table.n_elts == 0 || index->elt_table.n_elts > index->elt_table.max_n_elts) {
        snprintf(err_msg, err_msg_size, "invalid elt_table counts: n_elts=%" PRIu32 " max=%" PRIu32,
                 index->elt_table.n_elts, index->elt_table.max_n_elts);
        return 1;
    }
    if (index->ref_table.n_refs > index->ref_table.max_n_refs) {
        snprintf(err_msg, err_msg_size, "invalid ref_table counts: n_refs=%" PRIu32 " max=%" PRIu32,
                 index->ref_table.n_refs, index->ref_table.max_n_refs);
        return 1;
    }
    if (index->ref_event_table.n_events > index->ref_event_table.max_n_events) {
        snprintf(err_msg, err_msg_size, "invalid ref_event_table counts: n_events=%" PRIu32 " max=%" PRIu32,
                 index->ref_event_table.n_events, index->ref_event_table.max_n_events);
        return 1;
    }
    if (index->name_table.n_names > index->name_table.max_n_names) {
        snprintf(err_msg, err_msg_size, "invalid name_table counts: n_names=%" PRIu32 " max=%" PRIu32,
                 index->name_table.n_names, index->name_table.max_n_names);
        return 1;
    }
    if (index->string_pool.pool_nbytes < 0 ||
        index->string_pool.pool_nbytes > index->string_pool.max_pool_nbytes) {
        snprintf(err_msg, err_msg_size, "invalid string_pool counts: nbytes=%" PRId64 " max=%" PRId64,
                 index->string_pool.pool_nbytes, index->string_pool.max_pool_nbytes);
        return 1;
    }
    uint64_t pool_len = (uint64_t)index->string_pool.pool_nbytes;

    if (index->names_ref_idx != RDSI_NO_IDX) {
        if (index->names_ref_idx == 0 || index->names_ref_idx > index->ref_table.n_refs) {
            snprintf(err_msg, err_msg_size, "names_ref_idx %" PRIu32 " out of range (n_refs=%" PRIu32 ")",
                     index->names_ref_idx, index->ref_table.n_refs);
            return 1;
        }
        if (index->ref_table.ref_table[index->names_ref_idx - 1].ref_kind != SYMSXP) {
            snprintf(err_msg, err_msg_size, "names_ref_idx %" PRIu32 " does not point to SYMSXP",
                     index->names_ref_idx);
            return 1;
        }
    }

    /* 1. Validate ref_table */
    for (uint32_t i = 0; i < index->ref_table.n_refs; i++) {
        const rdsi_ref_row_t *rf = &index->ref_table.ref_table[i];
        if (rf->ref_index != i + 1) {
            snprintf(err_msg, err_msg_size, "ref[%u].ref_index=%u != %u", i, rf->ref_index, i + 1);
            return 1;
        }
        if (rf->ref_voffset < index->header.data_start_voffset || rf->ref_voffset >= file_size) {
            snprintf(err_msg, err_msg_size, "ref[%u].ref_voffset=%" PRIu64 " out of file bounds [%" PRIu64 ", %" PRIu64 ")",
                     i, rf->ref_voffset, index->header.data_start_voffset, file_size);
            return 1;
        }
        if (rf->ref_end_voffset <= rf->ref_voffset || rf->ref_end_voffset > file_size) {
            snprintf(err_msg, err_msg_size, "ref[%u].ref_end_voffset=%" PRIu64 " invalid for ref_voffset=%" PRIu64 " (file_size=%" PRIu64 ")",
                     i, rf->ref_end_voffset, rf->ref_voffset, file_size);
            return 1;
        }
        if (rf->str_pool_offset != UINT64_MAX) {
            if (rf->str_nbytes < 0 ||
                rf->str_pool_offset > pool_len ||
                (uint64_t)rf->str_nbytes > pool_len - rf->str_pool_offset) {
                snprintf(err_msg, err_msg_size, "ref[%u] string [%" PRIu64 ", +%" PRId64 ") exceeds pool %" PRIu64,
                         i, rf->str_pool_offset, rf->str_nbytes, pool_len);
                return 1;
            }
        }
        if (rf->ref_kind == SYMSXP && rf->str_nbytes < 0) {
            snprintf(err_msg, err_msg_size, "ref[%u] SYMSXP has negative str_nbytes %" PRId64, i, rf->str_nbytes);
            return 1;
        }
    }

    /* 1b. Validate ref_event_table */
    uint32_t n_def_events = 0;
    for (uint32_t i = 0; i < index->ref_event_table.n_events; i++) {
        const rdsi_ref_event_t *ev = &index->ref_event_table.events[i];
        if (ev->voffset < index->header.data_start_voffset || ev->voffset >= file_size) {
            snprintf(err_msg, err_msg_size, "ref_event[%u].voffset=%" PRIu64 " out of file bounds",
                     i, ev->voffset);
            return 1;
        }
        if (i > 0 && ev->voffset <= index->ref_event_table.events[i - 1].voffset) {
            snprintf(err_msg, err_msg_size, "ref_event[%u].voffset=%" PRIu64 " not strictly increasing (prev=%" PRIu64 ")",
                     i, ev->voffset, index->ref_event_table.events[i - 1].voffset);
            return 1;
        }
        if (ev->ref_idx == 0 || ev->ref_idx > index->ref_table.n_refs) {
            snprintf(err_msg, err_msg_size, "ref_event[%u].ref_idx=%u out of range (n_refs=%u)",
                     i, ev->ref_idx, index->ref_table.n_refs);
            return 1;
        }
        const rdsi_ref_row_t *rf = &index->ref_table.ref_table[ev->ref_idx - 1];
        if (ev->is_def == 1) {
            if (ev->nbytes != 0 || ev->voffset != rf->ref_voffset) {
                snprintf(err_msg, err_msg_size, "ref_event[%u] def mismatch (voff=%" PRIu64 ", ref_voff=%" PRIu64 ", nbytes=%u)",
                         i, ev->voffset, rf->ref_voffset, ev->nbytes);
                return 1;
            }
            n_def_events++;
        } else if (ev->is_def == 0) {
            if ((ev->nbytes != 4 && ev->nbytes != 8) || ev->voffset + ev->nbytes > file_size) {
                snprintf(err_msg, err_msg_size, "ref_event[%u] invalid REFSXP nbytes=%u at voff=%" PRIu64,
                         i, ev->nbytes, ev->voffset);
                return 1;
            }
            if (ev->voffset <= rf->ref_voffset) {
                snprintf(err_msg, err_msg_size, "ref_event[%u] REFSXP at %" PRIu64 " precedes def at %" PRIu64,
                         i, ev->voffset, rf->ref_voffset);
                return 1;
            }
        } else {
            snprintf(err_msg, err_msg_size, "ref_event[%u] invalid is_def=%u", i, ev->is_def);
            return 1;
        }
    }
    if (n_def_events != index->ref_table.n_refs) {
        snprintf(err_msg, err_msg_size, "ref_event_table has %u def events, expected n_refs=%u",
                 n_def_events, index->ref_table.n_refs);
        return 1;
    }

    /* 2. Validate name_table */
    for (uint32_t i = 0; i < index->name_table.n_names; i++) {
        const rdsi_name_row_t *nm = &index->name_table.name_table[i];
        if (nm->str_nbytes < 0) {
            snprintf(err_msg, err_msg_size, "name[%u].str_nbytes=%" PRId64 " < 0", i, nm->str_nbytes);
            return 1;
        }
        if (nm->str_offset != UINT64_MAX) {
            if (nm->str_offset > pool_len ||
                (uint64_t)nm->str_nbytes > pool_len - nm->str_offset) {
                snprintf(err_msg, err_msg_size, "name[%u] string [%" PRIu64 ", +%" PRId64 ") exceeds pool %" PRIu64,
                         i, nm->str_offset, nm->str_nbytes, pool_len);
                return 1;
            }
        } else if (nm->str_nbytes != 0) {
            snprintf(err_msg, err_msg_size, "name[%u] has UINT64_MAX offset with non-zero len %" PRId64,
                     i, nm->str_nbytes);
            return 1;
        }
    }

    /* 3. Validate elt_table + exact disjoint partition of elt_table & name_table */
    uint32_t n_elts = index->elt_table.n_elts;
    uint32_t n_names = index->name_table.n_names;
    uint8_t *elt_seen = calloc(n_elts, 1);
    uint8_t *name_seen = n_names ? calloc(n_names, 1) : NULL;
    if (!elt_seen || (n_names && !name_seen)) {
        free(elt_seen);
        free(name_seen);
        snprintf(err_msg, err_msg_size, "validator OOM");
        return 1;
    }
    elt_seen[0] = 1; /* root is owned by tree root */

    int ret = 0;
    for (uint32_t i = 0; i < n_elts; i++) {
        const rdsi_elt_row_t *r = &index->elt_table.elt_table[i];

        /* payload voffsets */
        if (r->payload_start_voffset < index->header.data_start_voffset ||
            r->payload_start_voffset > r->payload_end_voffset ||
            r->payload_end_voffset > file_size) {
            snprintf(err_msg, err_msg_size,
                     "elt[%u] invalid payload voff [%" PRIu64 ", %" PRIu64 ") for file [%" PRIu64 ", %" PRIu64 "]",
                     i, r->payload_start_voffset, r->payload_end_voffset,
                     index->header.data_start_voffset, file_size);
            ret = 1; goto done;
        }

        /* attrib voffsets */
        if (r->attrib_start_voffset != UINT64_MAX) {
            if (r->attrib_end_voffset == UINT64_MAX ||
                r->attrib_start_voffset < index->header.data_start_voffset ||
                r->attrib_start_voffset > r->attrib_end_voffset ||
                r->attrib_end_voffset > file_size) {
                snprintf(err_msg, err_msg_size,
                         "elt[%u] invalid attrib voff [%" PRIu64 ", %" PRIu64 ")",
                         i, r->attrib_start_voffset, r->attrib_end_voffset);
                ret = 1; goto done;
            }
        } else if (r->attrib_end_voffset != UINT64_MAX) {
            snprintf(err_msg, err_msg_size, "elt[%u] attrib_start=UINT64_MAX but attrib_end=%" PRIu64,
                     i, r->attrib_end_voffset);
            ret = 1; goto done;
        }

        /* first_elt_voffset */
        if (r->first_elt_voffset != UINT64_MAX) {
            if (r->first_elt_voffset < r->payload_start_voffset ||
                r->first_elt_voffset > r->payload_end_voffset) {
                snprintf(err_msg, err_msg_size,
                         "elt[%u] first_elt_voffset %" PRIu64 " outside payload [%" PRIu64 ", %" PRIu64 "]",
                         i, r->first_elt_voffset, r->payload_start_voffset, r->payload_end_voffset);
                ret = 1; goto done;
            }
        }

        /* parent_idx */
        if (i == 0) {
            if (r->parent_idx != RDSI_NO_IDX) {
                snprintf(err_msg, err_msg_size, "root elt[0] has parent_idx=%u", r->parent_idx);
                ret = 1; goto done;
            }
        } else {
            if (r->parent_idx == RDSI_NO_IDX || r->parent_idx >= n_elts || r->parent_idx == i) {
                snprintf(err_msg, err_msg_size, "elt[%u] invalid parent_idx=%u (n_elts=%u)",
                         i, r->parent_idx, n_elts);
                ret = 1; goto done;
            }
        }

        /* children range, back-links, disjointness, role, & monotonic voffsets */
        if (r->n_kids > 0) {
            if (r->first_elt_idx == RDSI_NO_IDX ||
                (uint64_t)r->first_elt_idx + r->n_kids > n_elts) {
                snprintf(err_msg, err_msg_size, "elt[%u] kids [%u, +%u) exceed n_elts=%u",
                         i, r->first_elt_idx, r->n_kids, n_elts);
                ret = 1; goto done;
            }
            offset prev_end = (r->first_elt_voffset != UINT64_MAX)
                              ? r->first_elt_voffset
                              : r->payload_start_voffset;
            for (uint32_t k = 0; k < r->n_kids; k++) {
                uint32_t kid_idx = r->first_elt_idx + k;
                const rdsi_elt_row_t *kid = &index->elt_table.elt_table[kid_idx];
                if (kid->parent_idx != i) {
                    snprintf(err_msg, err_msg_size, "elt[%u] kid[%u]=elt[%u] has parent_idx=%u != %u",
                             i, k, kid_idx, kid->parent_idx, i);
                    ret = 1; goto done;
                }
                if (kid->attr_tag_ref_idx != RDSI_NO_IDX) {
                    snprintf(err_msg, err_msg_size, "elt[%u] kid[%u]=elt[%u] has non-empty attr_tag_ref_idx=%u",
                             i, k, kid_idx, kid->attr_tag_ref_idx);
                    ret = 1; goto done;
                }
                if (elt_seen[kid_idx]) {
                    snprintf(err_msg, err_msg_size, "elt[%u] claimed more than once (overlap in elt_table)",
                             kid_idx);
                    ret = 1; goto done;
                }
                elt_seen[kid_idx] = 1;
                if (kid->payload_start_voffset < prev_end ||
                    kid->payload_end_voffset > r->payload_end_voffset) {
                    snprintf(err_msg, err_msg_size,
                             "elt[%u] kid[%u]=elt[%u] voff [%" PRIu64 ", %" PRIu64 ") not monotonic within [%" PRIu64 ", %" PRIu64 ")",
                             i, k, kid_idx, kid->payload_start_voffset, kid->payload_end_voffset,
                             prev_end, r->payload_end_voffset);
                    ret = 1; goto done;
                }
                prev_end = (kid->attrib_end_voffset != UINT64_MAX && kid->attrib_end_voffset > kid->payload_end_voffset)
                           ? kid->attrib_end_voffset
                           : kid->payload_end_voffset;
            }
        } else if (r->first_elt_idx != RDSI_NO_IDX) {
            snprintf(err_msg, err_msg_size, "elt[%u] n_kids=0 but first_elt_idx=%u", i, r->first_elt_idx);
            ret = 1; goto done;
        }

        /* attributes range, back-links, & disjointness */
        if (r->n_attrib > 0) {
            if (r->first_attr_elt_idx == RDSI_NO_IDX ||
                (uint64_t)r->first_attr_elt_idx + r->n_attrib > n_elts) {
                snprintf(err_msg, err_msg_size, "elt[%u] attrs [%u, +%u) exceed n_elts=%u",
                         i, r->first_attr_elt_idx, r->n_attrib, n_elts);
                ret = 1; goto done;
            }
            for (uint32_t k = 0; k < r->n_attrib; k++) {
                uint32_t attr_idx = r->first_attr_elt_idx + k;
                if (index->elt_table.elt_table[attr_idx].parent_idx != i) {
                    snprintf(err_msg, err_msg_size, "elt[%u] attr[%u]=elt[%u] has parent_idx=%u != %u",
                             i, k, attr_idx, index->elt_table.elt_table[attr_idx].parent_idx, i);
                    ret = 1; goto done;
                }
                if (elt_seen[attr_idx]) {
                    snprintf(err_msg, err_msg_size, "elt[%u] claimed more than once (overlap in elt_table)",
                             attr_idx);
                    ret = 1; goto done;
                }
                elt_seen[attr_idx] = 1;
            }
        } else if (r->first_attr_elt_idx != RDSI_NO_IDX) {
            snprintf(err_msg, err_msg_size, "elt[%u] n_attrib=0 but first_attr_elt_idx=%u",
                     i, r->first_attr_elt_idx);
            ret = 1; goto done;
        }

        /* interned names range & disjointness */
        if (r->first_names_idx != RDSI_NO_IDX) {
            if (r->n_kids == 0 ||
                (uint64_t)r->first_names_idx + r->n_kids > n_names) {
                snprintf(err_msg, err_msg_size, "elt[%u] names [%u, +%u) exceed n_names=%u",
                         i, r->first_names_idx, r->n_kids, n_names);
                ret = 1; goto done;
            }
            for (uint32_t k = 0; k < r->n_kids; k++) {
                uint32_t nm_idx = r->first_names_idx + k;
                if (name_seen[nm_idx]) {
                    snprintf(err_msg, err_msg_size, "name[%u] claimed more than once (overlap in name_table)",
                             nm_idx);
                    ret = 1; goto done;
                }
                name_seen[nm_idx] = 1;
            }
        }

        /* ref_row_idx */
        if (r->ref_row_idx != RDSI_NO_IDX) {
            if (r->ref_row_idx == 0 || r->ref_row_idx > index->ref_table.n_refs) {
                snprintf(err_msg, err_msg_size, "elt[%u] ref_row_idx=%u out of range (n_refs=%u)",
                         i, r->ref_row_idx, index->ref_table.n_refs);
                ret = 1; goto done;
            }
        }

        /* attr_tag_ref_idx */
        if (r->attr_tag_ref_idx != RDSI_NO_IDX) {
            if (r->attr_tag_ref_idx == 0 || r->attr_tag_ref_idx > index->ref_table.n_refs) {
                snprintf(err_msg, err_msg_size, "elt[%u] attr_tag_ref_idx=%u out of range (n_refs=%u)",
                         i, r->attr_tag_ref_idx, index->ref_table.n_refs);
                ret = 1; goto done;
            }
            if (index->ref_table.ref_table[r->attr_tag_ref_idx - 1].ref_kind != SYMSXP) {
                snprintf(err_msg, err_msg_size, "elt[%u] attr_tag_ref_idx=%u does not refer to SYMSXP",
                         i, r->attr_tag_ref_idx);
                ret = 1; goto done;
            }
        }
    }

    /* 4. Check for orphan rows in elt_table and name_table */
    for (uint32_t i = 0; i < n_elts; i++) {
        if (!elt_seen[i]) {
            snprintf(err_msg, err_msg_size, "orphan elt[%u] not covered by any parent's contiguous block", i);
            ret = 1; goto done;
        }
    }
    for (uint32_t i = 0; i < n_names; i++) {
        if (!name_seen[i]) {
            snprintf(err_msg, err_msg_size, "orphan name[%u] not covered by any container's names block", i);
            ret = 1; goto done;
        }
    }

done:
    free(elt_seen);
    free(name_seen);
    return ret;
}

static uint64_t get_file_size(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return UINT64_MAX;
    return (uint64_t)st.st_size;
}

static int check_valid_file(const char *path) {
    uint64_t fsize = get_file_size(path);
    rdsi_input_t *stream = create_rdsi_stream(path, raw);
    if (!stream) {
        printf("[FAIL] could not open %s\n", path);
        return 1;
    }
    rdsi_index_t *idx = build_rdsi_index(stream);
    char err[256] = {0};
    int rc = rdsi_validate_index(idx, fsize, err, sizeof(err));
    if (rc == 0) {
        printf("[PASS] validate %-28s (all invariants ok)\n", path);
    } else {
        printf("[FAIL] validate %-28s: %s\n", path, err);
    }
    free_rdsi_index(idx);
    free_rdsi_input(stream);
    return rc;
}

/* Helper macro to mutate an index field, verify validator rejects it, and restore */
#define TEST_MUTATION(label, setup_stmt, restore_stmt) do { \
    setup_stmt; \
    char err[256] = {0}; \
    int rc = rdsi_validate_index(idx, fsize, err, sizeof(err)); \
    restore_stmt; \
    if (rc != 0) { \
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
    const char *files[] = {"src/src_tests/data/test.rds", "src/src_tests/data/grow_test.rds"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        if (check_valid_file(files[i]) == 0) passed++;
        else failed++;
    }

    /* 2. Inject synthetic corruptions into a valid in-memory index (simulating bad .rdsi load) */
    const char *base_path = "src/src_tests/data/test.rds";
    uint64_t fsize = get_file_size(base_path);
    rdsi_input_t *stream = create_rdsi_stream(base_path, raw);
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
          idx->elt_table.elt_table[18].attr_tag_ref_idx = idx->ref_table.n_refs + 1; },
        { idx->elt_table.elt_table[18].attr_tag_ref_idx = saved_u32; });

    TEST_MUTATION("attr_tag_ref_idx == 0",
        { saved_u32 = idx->elt_table.elt_table[18].attr_tag_ref_idx;
          idx->elt_table.elt_table[18].attr_tag_ref_idx = 0; },
        { idx->elt_table.elt_table[18].attr_tag_ref_idx = saved_u32; });

    TEST_MUTATION("attr_tag_ref_idx non-SYMSXP",
        { saved_u32 = idx->elt_table.elt_table[18].attr_tag_ref_idx;
          idx->elt_table.elt_table[18].attr_tag_ref_idx = 8; /* ENVSXP in test.rds */ },
        { idx->elt_table.elt_table[18].attr_tag_ref_idx = saved_u32; });

    TEST_MUTATION("ref_row_idx > n_refs",
        { saved_u32 = idx->elt_table.elt_table[12].ref_row_idx;
          idx->elt_table.elt_table[12].ref_row_idx = idx->ref_table.n_refs + 5; },
        { idx->elt_table.elt_table[12].ref_row_idx = saved_u32; });

    TEST_MUTATION("parent_idx >= n_elts",
        { saved_u32 = idx->elt_table.elt_table[1].parent_idx;
          idx->elt_table.elt_table[1].parent_idx = idx->elt_table.n_elts; },
        { idx->elt_table.elt_table[1].parent_idx = saved_u32; });

    TEST_MUTATION("child parent_idx mismatch",
        { saved_u32 = idx->elt_table.elt_table[22].parent_idx;
          idx->elt_table.elt_table[22].parent_idx = 0; /* should be 11 */ },
        { idx->elt_table.elt_table[22].parent_idx = saved_u32; });

    TEST_MUTATION("first_elt_idx + n_kids > n_elts",
        { saved_u32 = idx->elt_table.elt_table[0].n_kids;
          idx->elt_table.elt_table[0].n_kids = idx->elt_table.n_elts; },
        { idx->elt_table.elt_table[0].n_kids = saved_u32; });

    TEST_MUTATION("first_names_idx + n_kids > n_names",
        { saved_u32 = idx->elt_table.elt_table[0].first_names_idx;
          idx->elt_table.elt_table[0].first_names_idx = idx->name_table.n_names; },
        { idx->elt_table.elt_table[0].first_names_idx = saved_u32; });

    TEST_MUTATION("payload_end_voffset > file_size",
        { saved_off = idx->elt_table.elt_table[0].payload_end_voffset;
          idx->elt_table.elt_table[0].payload_end_voffset = fsize + 1; },
        { idx->elt_table.elt_table[0].payload_end_voffset = saved_off; });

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
        { saved_off = idx->elt_table.elt_table[2].payload_start_voffset;
          idx->elt_table.elt_table[2].payload_start_voffset = idx->elt_table.elt_table[1].payload_start_voffset; },
        { idx->elt_table.elt_table[2].payload_start_voffset = saved_off; });

    TEST_MUTATION("orphan name_table row",
        { saved_u32 = idx->elt_table.elt_table[0].first_names_idx;
          idx->elt_table.elt_table[0].first_names_idx = RDSI_NO_IDX; /* leaves all 17 names orphaned */ },
        { idx->elt_table.elt_table[0].first_names_idx = saved_u32; });

    free_rdsi_index(idx);
    free_rdsi_input(stream);

    printf("Validator summary: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
