#include "indexrds.h"

typedef struct {
    rdsi_index_t *index;
    offset elt_pos;
    offset name_pos;
    offset attrib_pos;
} rdsi_cursor_t;


typedef struct {
    uint32_t max_cursors;
    uint32_t ncursors;
    rdsi_cursor_t *cursor_table;
} rdsi_traversal_step_t;

// apply step to cursor to get matchset for that set starting at that cursor
int step_through_cursor(rdsi_cursor_t cursor, rdsipath_step_t step,
                        rdsi_traversal_step_t *tv_out);

int append_cursors(rdsi_traversal_step_t src, rdsi_traversal_step_t *dst);


int traverse_cursors(rdsi_traversal_step_t tv_in, rdsipath_step_t step, rdsi_traversal_step_t *result) {
  int failed;
  rdsi_traversal_step_t scratch = {0};
  for (uint32_t i = 0; i < tv_in.ncursors; i++) {
    failed = step_through_cursor(tv_in.cursor_table[i], step, &scratch);
    if (failed) {
        if (scratch.cursor_table)free(scratch.cursor_table);
        return -1;
    }
    if (scratch.ncursors) {
        failed = append_cursors(scratch, result);
        if (failed) {
            if (scratch.cursor_table)free(scratch.cursor_table);
            return -1;
        }
    }
    scratch.ncursors = 0;
  }
  if (scratch.cursor_table) free(scratch.cursor_table);
  return 0;
}

int append_cursors(rdsi_traversal_step_t src, rdsi_traversal_step_t *dst) {
    if (dst->max_cursors - dst->ncursors < src.ncursors) {
        uint32_t new_max = dst->max_cursors;
        if (new_max == 0) new_max = 4;
        while (new_max - dst->ncursors < src.ncursors){
            new_max *= 2;
        }
        rdsi_cursor_t *new_table = (rdsi_cursor_t *) realloc(dst->cursor_table, new_max * sizeof(rdsi_cursor_t));
        if (!new_table) return -1;
        dst->cursor_table = new_table;
        dst->max_cursors = new_max;
    }
    for (uint32_t i = 0; i < src.ncursors; i++) {
        dst->cursor_table[dst->ncursors] = src.cursor_table[i];
        dst->ncursors++;
    }
    return 0;
}

int step_through_cursor(rdsi_cursor_t cursor, rdsipath_step_t step, rdsipath_stream_t path, rdsi_traversal_step_t *tv_out) {
    uint32_t idx = 0;
    uint32_t nkids = 
    
    
    return 0;
}

bool name_match(rdsi_index_t *index, rdsi_name_row_t *cand_name, rdsipath_step_t step, rdsipath_stream_t path) {
    if (cand_name->str_nbytes != step.name.len) return false;
    if (step.name.len == 0) return true; // both are ""
    return memcmp(index->string_pool.pool + cand_name->str_offset, path.stream + step.name.start, step.name.len) == 0;
}

