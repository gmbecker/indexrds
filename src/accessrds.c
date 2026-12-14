#include "indexrds.h"

typedef struct {
    rdsi_index_t *index;
    uint32_t elt_pos;    // index into elt_table (RDSI_NO_IDX if none)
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

rdsi_return_t cursor_full_subtree(rdsi_cursor_t cursor, rdsipath_stream_t path, rdsipath_step_t step, rdsi_traversal_step_t *tv_out);


bool rdsipath_name_match(rdsi_index_t *index, uint32_t elt_idx, uint32_t i,
                     rdsipath_name_t targ, rdsipath_stream_t path);

bool do_one_pred(rdsi_cursor_t cursor, uint32_t cursor_idx, rdsipath_predicate_t cur_pred,
                 rdsipath_stream_t path);

rdsi_return_t one_cursor_apply_preds(rdsi_cursor_t *cursors, uint32_t cursor_idx,
                                     rdsipath_step_t step, rdsipath_stream_t *path);

rdsi_return_t traverse_cursors(rdsi_traversal_step_t tv_in, rdsipath_step_t step,
                               rdsipath_stream_t path, rdsi_traversal_step_t *result) {
  rdsi_traversal_step_t scratch = {0};
  for (uint32_t i = 0; i < tv_in.ncursors; i++) {
    RDSI_ON_ERR_FREE_RET(scratch.cursor_table,
                      step_through_cursor(tv_in.cursor_table[i], step, path, &scratch));
    if (scratch.ncursors) {
      RDSI_ON_ERR_FREE_RET(scratch.cursor_table, append_cursors(scratch, result));
    }
    scratch.ncursors = 0;
  }
  free(scratch.cursor_table);
  return RDSI_SUCCESS;
}

rdsi_return_t append_cursors(rdsi_traversal_step_t src, rdsi_traversal_step_t *dst) {
    rdsi_return_t failure;
    RDSI_MAYBE_GROW(dst->cursor_table, dst->ncursors, dst->max_cursors, src.ncursors, 512, failure);
    if (failure) return failure;
    for (uint32_t i = 0; i < src.ncursors; i++) {
        dst->cursor_table[dst->ncursors] = src.cursor_table[i];
        dst->ncursors++;
    }
    return RDSI_SUCCESS;
}

static inline rdsi_ref_row_t *rdsi_attr_tag_ref(rdsi_index_t *index, uint32_t attr_elt_idx) {
    uint32_t tag_ref = index->elt_table.elt_table[attr_elt_idx].attr_tag_ref_idx;
    if (tag_ref == RDSI_NO_IDX)
        return NULL;
    return &index->ref_table.ref_table[tag_ref - 1];
}

rdsi_return_t step_through_cursor(rdsi_cursor_t cursor, rdsipath_step_t step,
                                  rdsipath_stream_t path, rdsi_traversal_step_t *tv_out) {
                                    if (step.axis == DESCENDENT) {
                                      return cursor_full_subtree(cursor, path, step, tv_out);
                                    }
    rdsi_return_t failure;
    uint32_t scratch_max_cursors = 16;
    rdsi_cursor_t *scratch_cursors = calloc(scratch_max_cursors, sizeof(rdsi_cursor_t));
    uint32_t scratch_ncursors = 0;
    if (!scratch_cursors)
      return RDSI_MEM_ERR;

    if (step.name.type == HERE) {
        scratch_cursors[scratch_ncursors] = cursor;
        scratch_ncursors++;
    } else if (step.name.type == PARENT) {
        cursor.elt_pos = cursor.index->elt_table.elt_table[cursor.elt_pos].parent_idx;
        if (cursor.elt_pos != RDSI_NO_IDX) {
            scratch_cursors[scratch_ncursors] = cursor;
            scratch_ncursors++;
        }
    } else { // step.name.type == NO_NAME
      rdsi_elt_row_t cur_elt =
          cursor.index->elt_table.elt_table[cursor.elt_pos];
      bool ated =
          (step.name.type == NAME_ATED || step.name.type == NAME_ATED_QUOTED);
      bool need_name = (step.name.type == NAME_BARE ||
                        step.name.type == NAME_QUOTED || ated);
      uint32_t base_idx =
          ated ? cur_elt.first_attr_elt_idx : cur_elt.first_elt_idx;
      uint32_t ntocheck = ated ? cur_elt.n_attrib : cur_elt.n_kids;
      bool missing_names =
          !ated && need_name && cur_elt.first_names_idx == RDSI_NO_IDX;

      // no possible matches here
      if (ntocheck == 0 || base_idx == RDSI_NO_IDX || missing_names) {
        free(scratch_cursors);
        return RDSI_SUCCESS;
      }

      bool name_pass;
      // we have candidate(s)

      for (uint32_t i = 0; i < ntocheck; i++) {
        if (!need_name) {
          name_pass = true;
        } else {
          name_pass = rdsipath_name_match(cursor.index, cursor.elt_pos, i,
                                          step.name, path);
        }
        if (name_pass) {
          // all candidates pass here,will be trimmed by predicate(s)
          RDSI_MAYBE_GROW(scratch_cursors, scratch_ncursors,
                          scratch_max_cursors, 1, 256, failure);
          RDSI_ON_ERR_FREE_RET(scratch_cursors, failure);
          scratch_cursors[scratch_ncursors].elt_pos = base_idx + i;
          scratch_cursors[scratch_ncursors].index = cursor.index;
          scratch_ncursors++;
        }
      }
    }
    if (scratch_ncursors == 0) {
      free(scratch_cursors);
      return RDSI_SUCCESS;
    }
    // predicates
    if (step.n_predicates > 0) {
      for (uint32_t i = 0; i < scratch_ncursors; i++) {
        RDSI_ON_ERR_FREE_RET(scratch_cursors,
                          one_cursor_apply_preds(scratch_cursors, i, step, &path));
      }
    }

    RDSI_MAYBE_GROW(tv_out->cursor_table, tv_out->ncursors, tv_out->max_cursors,
                    scratch_ncursors, 512, failure);
    RDSI_ON_ERR_FREE_RET(scratch_cursors, failure);
    for (uint32_t i = 0; i < scratch_ncursors; i++) {
      if (scratch_cursors[i].index == NULL) continue;
      tv_out->cursor_table[tv_out->ncursors] = scratch_cursors[i];
      tv_out->ncursors++;
    }
    free(scratch_cursors);

    return RDSI_SUCCESS;
}

rdsi_return_t name_or_tag(rdsi_index_t *index, uint32_t elt_idx, uint32_t i, rdsipath_name_type_t name_type, offset *str_offset_out, int64_t *len_out) {
    rdsi_elt_row_t cur_elt = index->elt_table.elt_table[elt_idx];
    switch (name_type) {
        case NAME_BARE:
        case NAME_QUOTED: {
            if (i >= cur_elt.n_kids) return RDSI_FORMAT_ERR;
            uint32_t first_name_idx = cur_elt.first_names_idx;
            if (first_name_idx == RDSI_NO_IDX) return RDSI_FORMAT_ERR;  
            rdsi_name_row_t cur_name_row = index->name_table.name_table[first_name_idx + i];
            *str_offset_out = cur_name_row.str_offset;
            *len_out = cur_name_row.str_nbytes;
            break;
        }
        case NAME_ATED:
        case NAME_ATED_QUOTED: {
            if (i >= cur_elt.n_attrib || cur_elt.first_attr_elt_idx == RDSI_NO_IDX) return RDSI_FORMAT_ERR;
            uint32_t attr_idx = cur_elt.first_attr_elt_idx + i;
            uint32_t tag_ref_idx = index->elt_table.elt_table[attr_idx].attr_tag_ref_idx;
            if (tag_ref_idx == RDSI_NO_IDX)
                return RDSI_FORMAT_ERR;
            rdsi_ref_row_t tag_row = index->ref_table.ref_table[tag_ref_idx - 1];
            *str_offset_out = tag_row.str_pool_offset;
            *len_out = tag_row.str_nbytes;
            break;
        }
        default:
            return RDSI_UNSUPPORTED_ERR;
    }
    return RDSI_SUCCESS;
}

bool rdsipath_name_match(rdsi_index_t *index, uint32_t elt_idx, uint32_t i,
                     rdsipath_name_t targ, rdsipath_stream_t path) {
    offset str_pool_off;
    int64_t str_pool_len;
    rdsi_return_t failure = name_or_tag(index, elt_idx, i, targ.type, &str_pool_off, &str_pool_len);
    if (failure != RDSI_SUCCESS) return false;
    if (str_pool_len < 0 || (offset) str_pool_len != targ.len) return false;
    if (str_pool_len == 0) return true;
    if (str_pool_off == UINT64_MAX) return false;
    return memcmp(index->string_pool.pool + str_pool_off, path.stream + targ.start, (size_t) str_pool_len) == 0;
}

uint32_t rdsi_first_match(rdsi_index_t *index, uint32_t elt_idx, rdsipath_name_t targ, rdsipath_stream_t path) {
  rdsi_elt_row_t cur_elt = index->elt_table.elt_table[elt_idx];
  bool ated = targ.type == NAME_ATED || targ.type == NAME_ATED_QUOTED;
  bool need_name = targ.type == NAME_BARE || targ.type == NAME_QUOTED || ated;
  uint32_t ntocheck = ated ? cur_elt.n_attrib : cur_elt.n_kids;
  uint32_t base_idx = ated ? cur_elt.first_attr_elt_idx : cur_elt.first_elt_idx;
  if (ntocheck == 0 || base_idx == RDSI_NO_IDX || 
    !need_name || (!ated && cur_elt.first_names_idx == RDSI_NO_IDX)) return RDSI_NO_IDX;
  for (uint32_t i = 0; i < ntocheck; i++) {
    if (rdsipath_name_match(index, elt_idx, i, targ, path)) {
      return base_idx + i;
    }
  }
  return RDSI_NO_IDX;
}

// NULL *cursors[cursor_idx] in case of not passing preds
// intended to be passed *scratch_cursors from step_through_cursor
// NOT the canonical cursors that will be returned from it
rdsi_return_t one_cursor_apply_preds(rdsi_cursor_t *cursors, uint32_t cursor_idx, rdsipath_step_t step, rdsipath_stream_t *path) {
    uint32_t npreds = step.n_predicates;
    uint32_t pred_idx = step.first_pred_offset;
    if (npreds == 0 || pred_idx == RDSI_NO_IDX)
      return RDSI_SUCCESS;
    rdsi_cursor_t cur_cursor = cursors[cursor_idx];
    rdsipath_predicate_t cur_pred = path->pred_table[pred_idx];

    uint32_t pred_grp_len = 0;
    uint32_t pred_grp_start = pred_idx;
    bool pass;

    uint32_t i = 0;
    while (pred_grp_start + pred_grp_len < pred_idx + npreds) {
      pred_grp_start = pred_idx + i;
      pass =
          do_one_pred(cur_cursor, cursor_idx, path->pred_table[pred_idx + i], *path);

      // find pred_grp_len for this block
      for (pred_grp_len = 1;
           (pred_grp_start + pred_grp_len) < (pred_idx + npreds) &&
           path->pred_table[pred_grp_start + pred_grp_len].chain_op != NO_CHAIN;
           pred_grp_len++) {}

      // handle any chained onto the first one
      for (uint32_t j = 1; j < pred_grp_len; j++) {
        cur_pred = path->pred_table[pred_grp_start + j];
        if (cur_pred.chain_op == PATHOR) {
          if (pass) {
            break;
          }
          pass = do_one_pred(cur_cursor, cursor_idx, cur_pred, *path);
        } else if (cur_pred.chain_op == PATHAND) {
          if (pass)
            pass = do_one_pred(cur_cursor, cursor_idx, cur_pred, *path);
        } else {
          return RDSI_UNSUPPORTED_ERR;
        }
      }
      if (!pass) break;
      i += pred_grp_len;
    }
    if (!pass)
      cursors[cursor_idx] = (rdsi_cursor_t) {0};
    return RDSI_SUCCESS;
}

bool do_one_pred(rdsi_cursor_t cursor, uint32_t cursor_idx, rdsipath_predicate_t cur_pred,
                 rdsipath_stream_t path) {

bool pass = false;
  switch (cur_pred.op) {
  case PATHPOS: {
    // one-based indexing
    pass = (int64_t)(cursor_idx + 1) == cur_pred.rhs.num_val;
    break;
  }
  case PATHNMEXIST:
  case PATHATEXIST: {
    pass = rdsi_first_match(cursor.index, cursor.elt_pos, cur_pred.lhs,
                            path) != RDSI_NO_IDX;
    break;
  }
  default:
    return false;
  } 
return pass;
}


rdsi_return_t cursor_full_subtree(rdsi_cursor_t cursor, rdsipath_stream_t path, rdsipath_step_t step, rdsi_traversal_step_t *tv_out) {
    uint32_t *desc_idxs = NULL;
    uint32_t n_idxs = 0;
    uint32_t max_idxs = 0;
    uint32_t cur_idx = cursor.elt_pos;
    rdsi_return_t failure;

    rdsi_elt_row_t tmpelt = {0};
    rdsi_index_t *index = cursor.index;

    RDSI_MAYBE_GROW(desc_idxs, 0, max_idxs, 1, 1024, failure);
    RDSI_ON_ERR_FREE_RET(desc_idxs, failure);
    desc_idxs[0] = cur_idx;
    n_idxs++;
    
    rdsipath_step_t next_step = step;
    next_step.axis = CHILD;

    // n_idxs is being dynamically grown within the loop here
    // so we won't be done until we've gathered all the descendents
    for (uint32_t i = 0; i < n_idxs; i++) {
        cur_idx = desc_idxs[i];        
        tmpelt = index->elt_table.elt_table[cur_idx];
        if (tmpelt.n_kids > 0 && tmpelt.first_elt_idx != RDSI_NO_IDX) {
            RDSI_MAYBE_GROW(desc_idxs, n_idxs, max_idxs, tmpelt.n_kids, 1024, failure);
            RDSI_ON_ERR_FREE_RET(desc_idxs, failure);
            for (uint32_t j = 0; j < tmpelt.n_kids; j++) {
                desc_idxs[n_idxs] = tmpelt.first_elt_idx + j;
                n_idxs++;
            }
        }
        if (tmpelt.n_attrib > 0 && tmpelt.first_attr_elt_idx != RDSI_NO_IDX) {
           RDSI_MAYBE_GROW(desc_idxs, n_idxs, max_idxs, tmpelt.n_attrib, 1024, failure);
            RDSI_ON_ERR_FREE_RET(desc_idxs, failure);
            for (uint32_t j = 0; j < tmpelt.n_attrib; j++) {
                desc_idxs[n_idxs] = tmpelt.first_attr_elt_idx + j;
                n_idxs++;
            }
 
        }
        
    }

    rdsi_cursor_t local_cursor = {0};
    for (uint32_t i = 0; i < n_idxs; i++) {
        local_cursor = (rdsi_cursor_t) {index, desc_idxs[i]};
        failure = step_through_cursor(local_cursor, next_step, path, tv_out);
        RDSI_ON_ERR_FREE_RET(desc_idxs, failure);
    }

    free(desc_idxs);
    return RDSI_SUCCESS;
}
