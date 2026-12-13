#include "indexrds.h"

typedef struct {
    rdsi_index_t *index;
    uint32_t elt_pos;    // index into elt_table (RDSI_NO_IDX if none)
    uint32_t name_pos;   // index into name_table (RDSI_NO_IDX if none)
    uint32_t attrib_pos; // index into elt_table for attribute (RDSI_NO_IDX if none)
} rdsi_cursor_t;


typedef struct {
    uint32_t max_cursors;
    uint32_t ncursors;
    rdsi_cursor_t *cursor_table;
} rdsi_traversal_step_t;

// apply step to cursor to get matchset for that set starting at that cursor
rdsi_return_t step_through_cursor(rdsi_cursor_t cursor, rdsipath_step_t step,
                                  rdsipath_stream_t path,
                                  rdsi_traversal_step_t *tv_out);

rdsi_return_t append_cursors(rdsi_traversal_step_t src, rdsi_traversal_step_t *dst);

bool name_match(rdsi_index_t *index, rdsi_name_row_t *cand_name, rdsipath_step_t step);

rdsi_return_t traverse_cursors(rdsi_traversal_step_t tv_in, rdsipath_step_t step,
                               rdsipath_stream_t path, rdsi_traversal_step_t *result) {
  rdsi_return_t failed;
  rdsi_traversal_step_t scratch = {0};
  for (uint32_t i = 0; i < tv_in.ncursors; i++) {
    failed = step_through_cursor(tv_in.cursor_table[i], step, path, &scratch);
    if (failed != RDSI_SUCCESS) {
        free(scratch.cursor_table);
        return failed;
    }
    if (scratch.ncursors) {
        failed = append_cursors(scratch, result);
        if (failed != RDSI_SUCCESS) {
            free(scratch.cursor_table);
            return failed;
        }
    }
    scratch.ncursors = 0;
  }
  free(scratch.cursor_table);
  return RDSI_SUCCESS;
}

rdsi_return_t append_cursors(rdsi_traversal_step_t src, rdsi_traversal_step_t *dst) {
    rdsi_return_t failure = RDSI_MAYBE_GROW(dst->cursor_table, dst->ncursors, dst->max_cursors, src.ncursors, 512);
    if (failure) return failure;
    for (uint32_t i = 0; i < src.ncursors; i++) {
        dst->cursor_table[dst->ncursors] = src.cursor_table[i];
        dst->ncursors++;
    }
    return RDSI_SUCCESS;
}

#define NAME_IS_ATTED(step) (step.name.type == ATED || step.name.type == ATED_QUOTED)

rdsi_return_t step_through_cursor(rdsi_cursor_t cursor, rdsipath_step_t step,
                                  rdsipath_stream_t path, rdsi_traversal_step_t *tv_out) {
    uint32_t nkids = cursor.index->elt_table.elt_table[cursor.elt_pos].n_kids;
    uint32_t cur_kid_idx = cursor.index->elt_table.elt_table[cursor.elt_pos].first_elt_idx;
    uint32_t cur_attr_idx = cursor.index->elt_table.elt_table[cur_kid_idx].first_attr_elt_idx;
    rdsi_cursor_t *scratch_cursors = calloc(16, sizeof(rdsi_cursor_t));
    uint32_t scratch_ncursors = 0;
    uint32_t scratch_max_cursors = 16;
    if (!scratch_cursors) return RDSI_MEM_ERR;
    bool has_targ_name = step.name.len != 0;
    
    bool ated = NAME_IS_ATTED(step);
    uint32_t first_name_idx = cursor.index->elt_table.elt_table[ated ? cursor.attrib_pos : cursor.elt_pos].first_names_idx;

    uint32_t ntocheck =
        ated ? cursor.index->elt_table.elt_table[cursor.attrib_pos].n_attrib
             : cursor.index->elt_table.elt_table[cursor.elt_pos].n_kids;
    // no possible matches here
    if (ntocheck == 0 || ntocheck == RDSI_NO_IDX) {
        tv_out->cursor_table = calloc(1, sizeof(rdsi_cursor_t));
        tv_out->max_cursors = 1;
        tv_out->ncursors = 0;
        free(scratch_cursors);
        return RDSI_SUCCESS;
    }
    bool name_pass;
    rdsi_return_t failure;
    // we have candidate(s)
    for (uint32_t i=0; i< ntocheck; i++) {
        if (!has_targ_name) {
            name_pass = true;
        } else {
            name_pass = name_match(cursor.index, cursor.index->name_table[first_name_idx + i], step);
        }
        if (name_pass) {
            // all candidates pass here,will be trimmed by predicate(s)
            failure = RDSI_MAYBE_GROW(scratch_cursors, scratch_ncursors, scratch_max_cursors, 1, 256);
            if (failure) {
                free(scratch_cursors);
                return failure;
            }
            if (ated) {
                scratch_cursors[scratch_ncursors].attrib_pos = idx + i;
                scratch_cursors[scratch_ncursors].elt_pos = cursor.elt_pos;
                scratch_cursors[scratch_ncursors].index = cursor.index;
            } else {
                scratch_cursors[scratch_ncursors].elt_pos = idx + i;
                scratch_cursors[scratch_ncursors].attrib_pos = cursor.attrib_pos;
                scratch_cursors[scratch_ncursors].index = cursor.index;
            }
            scratch_ncursors++;
        }
    }

    if (scratch_ncursors == 0) {
        tv_out->cursor_table = calloc(1, sizeof(rdsi_cursor_t));
        tv_out->max_cursors = 1;
        tv_out->ncursors = 0;
        free(scratch_cursors);
        return RDSI_SUCCESS;
    } else {
        failure = RDSI_MAYBE_GROW(tv_out->cursor_table, tv_out->ncursors, tv_out->max_cursors, scratch_ncursors, 512);
        if (failure) {
            free(scratch_cursors);
            return failure;
        }
        for (uint32_t i=0; i< scratch_ncursors; i++) {
            tv_out->cursor_table[tv_out->ncursors] = scratch_cursors[i];
            tv_out->ncursors++;
        }
        free(scratch_cursors);
    }
    return RDSI_SUCCESS;
}

bool name_match(rdsi_index_t *index, rdsi_name_row_t *cand_name, rdsipath_step_t step) {
    if (cand_name->str_nbytes < 0 || (offset) cand_name->str_nbytes != step.name.len) return false;
    if (step.name.len == 0) return true; // both are ""
    return memcmp(index->string_pool.pool + cand_name->str_offset, path.stream + step.name.start, step.name.len) == 0;
}

