#include "indexrds.h"
#include <stdint.h>

static rdsi_return_t traverse_step(rdsi_index_t *index, rdsi_matchset_t ms_in,
  rdsipath_step_t step, rdsipath_stream_t path, bool *seen,
                                   rdsi_matchset_t *result);

// apply step to a single elt_pos to get matches starting at that element
static rdsi_return_t step_through_elt(rdsi_index_t *index, uint32_t elt_pos,
                                      rdsipath_step_t step, rdsipath_stream_t path,
                                      bool *seen, rdsi_matchset_t *ms_out);

static rdsi_return_t append_matchset(rdsi_matchset_t src, bool *seen, rdsi_matchset_t *dst);

static rdsi_return_t elt_full_subtree(rdsi_index_t *index, rdsi_matchset_t ms_in,
                                      rdsipath_stream_t path, rdsipath_step_t step,
                                      bool *seen, rdsi_matchset_t *ms_out);

static bool rdsipath_name_match(rdsi_index_t *index, uint32_t elt_idx, uint32_t i,
                                rdsipath_name_t targ, rdsipath_stream_t path);

static rdsi_return_t do_one_pred(rdsi_index_t *index, uint32_t elt_pos,
                                 uint32_t alive_pos,
                                 rdsipath_predicate_t cur_pred,
                                 rdsipath_stream_t path, bool *pass_out);


static rdsi_return_t do_one_pred_block(rdsi_index_t *index,
                                       uint32_t *elt_idxs,
                                       uint32_t n_elt_idxs,
                                       bool *dead_idxs,
                                       uint32_t pred_grp_start,
                                       uint32_t pred_grp_len,
                                       rdsipath_step_t step,
                                       rdsipath_stream_t *path);

static rdsi_return_t
one_elt_apply_preds(rdsi_index_t *index, uint32_t *elt_idxs, uint32_t cand_idx,
                    uint32_t alive_pos, rdsipath_step_t step, bool *dead_idxs,
                    uint32_t pred_grp_start, uint32_t pred_grp_len,
                    rdsipath_stream_t *path);

static rdsi_return_t apply_comp_predicate(rdsi_index_t *index, uint32_t elt_idx,
                                          rdsipath_predicate_t pred, rdsipath_stream_t path, bool *out);
static rdsi_return_t pred_string_comp(rdsi_index_t *index, uint32_t elt_idx,
                                      rdsipath_predicate_t pred, rdsipath_stream_t path, bool *out);
static inline int64_t elt_field_attrib_val(rdsi_index_t *index, uint32_t elt_idx,
                                           rdsi_pred_cmp_t field);
static inline rdsi_return_t pred_num_comp(rdsi_index_t *index, uint32_t elt_idx,
                                          rdsipath_predicate_t pred, bool *out);
static rdsi_return_t pred_bool_comp(rdsi_index_t *index, uint32_t elt_idx,
                                    rdsipath_predicate_t pred, bool *out);

static rdsi_return_t apply_single_rdsipath(rdsi_index_t *index, const char *path_str,
                                           size_t path_len, rdsi_matchset_t *ms_out) {
  rdsipath_stream_t *path = rdsipath_stream_init_n(path_str, path_len);
  if (!path) return RDSI_MEM_ERR;
  rdsi_return_t failure = rdsipath_parse(path);
  if (failure != RDSI_SUCCESS) {
    rdsipath_free_stream(path);
    return failure;
  }

  rdsi_matchset_t cur = {0};
  RDSI_TABLE_PUSH(cur.elt_idxs, cur.elts, 0, 16, failure);
  if (failure != RDSI_SUCCESS) {
    rdsipath_free_stream(path);
    return failure;
  }

  bool *seen = NULL;
  for (uint32_t i = 0; i < path->steps.n_used; i++) {
    rdsipath_step_t step = path->step_table[i];
    bool is_parent = (step.n_names == 1 &&
                      path->name_table[step.first_name_offset].type == RDSI_PARENT);
    bool need_seen =
        (cur.elts.n_used > 1 && (step.axis == DESCENDENT || is_parent)) ||
        (step.axis == DESCENDENT && is_parent);
    if (need_seen) {
      if (!seen) {
        seen = calloc(index->elt_table.extent.n_used, sizeof(bool));
        if (!seen) {
          free(cur.elt_idxs);
          rdsipath_free_stream(path);
          return RDSI_MEM_ERR;
        }
      } else {
        memset(seen, 0, index->elt_table.extent.n_used * sizeof(bool));
      }
    }
    rdsi_matchset_t next = {0};
    failure = traverse_step(index, cur, step, *path, need_seen ? seen : NULL, &next);
    free(cur.elt_idxs);
    if (failure != RDSI_SUCCESS) {
      free(seen);
      free(next.elt_idxs);
      rdsipath_free_stream(path);
      return failure;
    }
    cur = next;
    if (cur.elts.n_used == 0) break;
  }

  free(seen);
  rdsipath_free_stream(path);
  *ms_out = cur;
  return RDSI_SUCCESS;
}

rdsi_return_t apply_rdsipath(rdsi_index_t *index, const char *path_str,
                             rdsi_matchset_t *ms_out) {
  if (!index || !path_str || !ms_out || index->elt_table.extent.n_used == 0)
    return RDSI_FORMAT_ERR;

  size_t len = strlen(path_str);
  if (len == 0) return RDSI_INVALID_PATH;

  uint32_t *ors = calloc(len, sizeof(uint32_t));
  if (!ors) return RDSI_MEM_ERR;

  uint32_t n_ors = 0;
  rdsi_return_t rc = find_top_level_ors(path_str, ors, &n_ors);
  if (rc != RDSI_SUCCESS) {
    free(ors);
    return rc;
  }

  bool *union_seen = NULL;
  if (n_ors > 0) {
    union_seen = calloc(index->elt_table.extent.n_used, sizeof(bool));
    if (!union_seen) {
      free(ors);
      return RDSI_MEM_ERR;
    }
  }

  rdsi_matchset_t combined = {0};
  for (uint32_t b = 0; b <= n_ors; b++) {
    size_t start = (b == 0) ? 0 : (size_t)ors[b - 1] + 1;
    size_t end = (b < n_ors) ? (size_t)ors[b] : len;
    rdsi_matchset_t branch_ms = {0};
    rc = apply_single_rdsipath(index, path_str + start, end - start, &branch_ms);
#define BAIL_OUT_IF_BAD if (rc != RDSI_SUCCESS) { \
      free(branch_ms.elt_idxs); \
      free(combined.elt_idxs);\
      free(union_seen);\
      free(ors);\
      return rc;\
    }
    BAIL_OUT_IF_BAD
    if (branch_ms.elts.n_used > 0) {
      if (union_seen) {
        rc = append_matchset(branch_ms, union_seen, &combined);
        BAIL_OUT_IF_BAD
      } else {
        combined = branch_ms;
        branch_ms.elt_idxs = NULL;
      }
    }
    free(branch_ms.elt_idxs);
  }
#undef BAIL_OUT_IF_BAD
  free(union_seen);
  free(ors);
  *ms_out = combined;
  return RDSI_SUCCESS;
}

static rdsi_return_t traverse_step(rdsi_index_t *index, rdsi_matchset_t ms_in,
                            rdsipath_step_t step, rdsipath_stream_t path,
                            bool *seen, rdsi_matchset_t *result) {
  if (step.axis == DESCENDENT) {
    return elt_full_subtree(index, ms_in, path, step, seen, result);
  }
  rdsi_matchset_t scratch = {0};
  for (uint32_t i = 0; i < ms_in.elts.n_used; i++) {
    RDSI_FREE_RET_ON_ERR(scratch.elt_idxs,
                         step_through_elt(index, ms_in.elt_idxs[i], step, path, seen, &scratch));
    if (scratch.elts.n_used) {
      RDSI_FREE_RET_ON_ERR(scratch.elt_idxs, append_matchset(scratch, NULL, result));
    }
    scratch.elts.n_used = 0;
  }
  free(scratch.elt_idxs);
  return RDSI_SUCCESS;
}

static rdsi_return_t append_matchset(rdsi_matchset_t src, bool *seen, rdsi_matchset_t *dst) {
    rdsi_return_t failure;
    RDSI_MAYBE_GROW(dst->elt_idxs, dst->elts, src.elts.n_used, 512, failure);
    RDSI_RET_ON_ERR(failure);
    for (uint32_t i = 0; i < src.elts.n_used; i++) {
        uint32_t elt_idx = src.elt_idxs[i];
        if (seen) {
            if (seen[elt_idx]) continue;
            seen[elt_idx] = true;
        }
        dst->elt_idxs[dst->elts.n_used] = elt_idx;
        dst->elts.n_used++;
    }
    return RDSI_SUCCESS;
}

// not static for direct unit testing
rdsi_return_t find_top_level_ors(const char *path, uint32_t *out, uint32_t *n_out) {
  if (!out || !n_out) return RDSI_INTERNAL_ERR;
  if (!path) return RDSI_INVALID_PATH;
  uint32_t len = strlen(path);
  if (len == 0) return RDSI_INVALID_PATH;
  uint32_t cur = 0;
  int16_t parens = 0;
  int16_t bracks = 0;
  bool in_squote = false;
  bool in_dquote = false;
  bool quoted = false;
  bool last_was_pipe = false;
  for (uint32_t i=0; i<len; i++) {
    quoted = in_squote || in_dquote;
    switch(path[i]) {
      case '(': if (!quoted) parens++; break;
      case ')': if (!quoted) parens--; break;
      case '[': if (!quoted) bracks++; break;
      case ']': if (!quoted) bracks--; break;
      case '\'': if (!in_dquote) in_squote = !in_squote; break;
      case '"': if (!in_squote) in_dquote = !in_dquote; break;
      case '|': {
        if (i == 0 || i == len - 1) return RDSI_INVALID_PATH;
        if (last_was_pipe && !quoted) return RDSI_INVALID_PATH;
        if (parens == 0 && bracks == 0 && !quoted) {
          out[cur] = i;
          cur++;
        }

        last_was_pipe = !quoted;
        break;
      }
      default: break;
    }
    if (parens < 0 || bracks < 0) return RDSI_INVALID_PATH;
    if (path[i] != '|') last_was_pipe = false;
  }
  if (in_squote || in_dquote || parens != 0 || bracks != 0) return RDSI_INVALID_PATH;
  *n_out = cur;
  return RDSI_SUCCESS;
}


static rdsi_return_t step_through_elt(rdsi_index_t *index, uint32_t elt_pos,
                               rdsipath_step_t step, rdsipath_stream_t path,
                               bool *seen, rdsi_matchset_t *ms_out) {
    if (step.n_names == 0) return RDSI_INVALID_PATH;
    rdsipath_name_t first_name = path.name_table[step.first_name_offset];
    if (step.n_names == 1 && first_name.type == RDSI_PARENT) {
        uint32_t parent = index->elt_table.elt_table[elt_pos].parent_idx;
        if (parent == RDSI_NO_IDX || (seen && seen[parent]))
            return RDSI_SUCCESS;
        if (seen) seen[parent] = true;
    }
    rdsi_return_t failure;
    rdsi_table_extent_t scratch_ext = {0, 16};
    uint32_t *scratch_elts = calloc(scratch_ext.n_alloc, sizeof(uint32_t));
    if (!scratch_elts)
      return RDSI_MEM_ERR;

    if (step.n_names == 1 && first_name.type == RDSI_HERE) {
        scratch_elts[scratch_ext.n_used] = elt_pos;
        scratch_ext.n_used++;
    } else if (step.n_names == 1 && first_name.type == RDSI_PARENT) {
        scratch_elts[scratch_ext.n_used] = index->elt_table.elt_table[elt_pos].parent_idx;
        scratch_ext.n_used++;
    } else { // RDSI_NAME (1 or compound), RDSI_WILDCARD, RDSI_NO_NAME
      rdsi_elt_row_t cur_elt = index->elt_table.elt_table[elt_pos];
      bool has_child = false;
      bool has_attr = false;
      for (uint32_t k = 0; k < step.n_names; k++) {
        if (path.name_table[step.first_name_offset + k].num_ats == 1)
          has_attr = true;
        else
          has_child = true;
      }

      if (has_child && cur_elt.n_kids > 0 && cur_elt.first_elt_idx != RDSI_NO_IDX) {
        for (uint32_t i = 0; i < cur_elt.n_kids; i++) {
          bool name_pass = false;
          for (uint32_t k = 0; k < step.n_names; k++) {
            rdsipath_name_t nm = path.name_table[step.first_name_offset + k];
            if (nm.num_ats != 0) continue;
            if (nm.type != RDSI_NAME || rdsipath_name_match(index, elt_pos, i, nm, path)) {
              name_pass = true;
              break;
            }
          }
          if (name_pass) {
            RDSI_TABLE_PUSH(scratch_elts, scratch_ext, cur_elt.first_elt_idx + i, 256, failure);
            RDSI_FREE_RET_ON_ERR(scratch_elts, failure);
          }
        }
      }

      if (has_attr && cur_elt.n_attrib > 0 && cur_elt.first_attr_elt_idx != RDSI_NO_IDX) {
        for (uint32_t i = 0; i < cur_elt.n_attrib; i++) {
          bool name_pass = false;
          for (uint32_t k = 0; k < step.n_names; k++) {
            rdsipath_name_t nm = path.name_table[step.first_name_offset + k];
            if (nm.num_ats != 1) continue;
            if (nm.type != RDSI_NAME || rdsipath_name_match(index, elt_pos, i, nm, path)) {
              name_pass = true;
              break;
            }
          }
          if (name_pass) {
            RDSI_TABLE_PUSH(scratch_elts, scratch_ext, cur_elt.first_attr_elt_idx + i, 256, failure);
            RDSI_FREE_RET_ON_ERR(scratch_elts, failure);
          }
        }
      }
    }
    if (scratch_ext.n_used == 0) {
      free(scratch_elts);
      return RDSI_SUCCESS;
    }
    // predicates
    if (step.n_predicates > 0) {
      // initialized to 0, ie false.
      bool *dead = calloc(scratch_ext.n_used, sizeof(bool));
      if (!dead) {
        free(scratch_elts);
        return RDSI_MEM_ERR;
      }
      uint32_t pred_end = (uint32_t)step.first_pred_offset + step.n_predicates;
      uint32_t grp_start = (uint32_t)step.first_pred_offset;
      uint32_t grp_len = 1;

      while (grp_start < pred_end) {
        while (grp_start + grp_len < pred_end &&
              path.pred_table[grp_start + grp_len].chain_op != NO_CHAIN) {
                grp_len++;
              }
              failure = do_one_pred_block(index, scratch_elts, scratch_ext.n_used, dead, grp_start, grp_len, step, &path);
              if (failure) {
                free(dead);
                free(scratch_elts);
                return failure;
              }
              grp_start = grp_start + grp_len;
              grp_len = 1;
      }
      free(dead);
    }

    RDSI_MAYBE_GROW(ms_out->elt_idxs, ms_out->elts, scratch_ext.n_used, 512, failure);
    RDSI_FREE_RET_ON_ERR(scratch_elts, failure);
    for (uint32_t i = 0; i < scratch_ext.n_used; i++) {
      if (scratch_elts[i] == RDSI_NO_IDX) continue;
      ms_out->elt_idxs[ms_out->elts.n_used] = scratch_elts[i];
      ms_out->elts.n_used++;
    }
    free(scratch_elts);

    return RDSI_SUCCESS;
}

static rdsi_return_t name_or_tag(rdsi_index_t *index, uint32_t elt_idx, uint32_t i, rdsipath_name_t targ, offset *str_offset_out, int64_t *len_out) {
    if (targ.type != RDSI_NAME) return RDSI_UNSUPPORTED_ERR;
    rdsi_elt_row_t cur_elt = index->elt_table.elt_table[elt_idx];
    switch (targ.num_ats) {
        case 0: {
            if (i >= cur_elt.n_kids) return RDSI_FORMAT_ERR;
            uint32_t first_name_idx = cur_elt.first_names_idx;
            if (first_name_idx == RDSI_NO_IDX) return RDSI_FORMAT_ERR;  
            rdsi_name_row_t cur_name_row = index->name_table.name_table[first_name_idx + i];
            *str_offset_out = cur_name_row.str_offset;
            *len_out = cur_name_row.str_nbytes;
            break;
        }
        case 1: {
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

static bool rdsipath_name_match(rdsi_index_t *index, uint32_t elt_idx, uint32_t i,
                     rdsipath_name_t targ, rdsipath_stream_t path) {
    offset str_pool_off;
    int64_t str_pool_len;
    rdsi_return_t failure = name_or_tag(index, elt_idx, i, targ, &str_pool_off, &str_pool_len);
    if (failure != RDSI_SUCCESS) return false;
    if (str_pool_len < 0 || (offset) str_pool_len != targ.len) return false;
    if (str_pool_len == 0) return true;
    if (str_pool_off == UINT64_MAX) return false;
    return memcmp(index->string_pool.pool + str_pool_off, path.stream + targ.start, (size_t) str_pool_len) == 0;
}

static uint32_t rdsi_first_match(rdsi_index_t *index, uint32_t elt_idx, rdsipath_name_t targ, rdsipath_stream_t path) {
  rdsi_elt_row_t cur_elt = index->elt_table.elt_table[elt_idx];
  bool ated = (targ.num_ats == 1);
  bool need_name = (targ.type == RDSI_NAME);
  uint32_t ntocheck = ated ? cur_elt.n_attrib : cur_elt.n_kids;
  uint32_t base_idx = ated ? cur_elt.first_attr_elt_idx : cur_elt.first_elt_idx;
  if (ntocheck == 0 || base_idx == RDSI_NO_IDX) return RDSI_NO_IDX;
  if (targ.type == RDSI_WILDCARD) return base_idx;
  if (!need_name || (!ated && cur_elt.first_names_idx == RDSI_NO_IDX)) return RDSI_NO_IDX;
  for (uint32_t i = 0; i < ntocheck; i++) {
    if (rdsipath_name_match(index, elt_idx, i, targ, path)) {
      return base_idx + i;
    }
  }
  return RDSI_NO_IDX;
}

static rdsi_return_t do_one_pred_block(rdsi_index_t *index,
                                       uint32_t *elt_idxs,
                                       uint32_t n_elt_idxs,
                                       bool *dead_idxs,
                                       uint32_t pred_grp_start,
                                       uint32_t pred_grp_len,
                                       rdsipath_step_t step,
                                       rdsipath_stream_t *path) {
  uint32_t alive_pos = 0;
  for (uint32_t i = 0; i < n_elt_idxs; i++) {
    if (!dead_idxs[i]) {
      RDSI_RET_ON_ERR(one_elt_apply_preds(index, elt_idxs, i, alive_pos, step,
                                          dead_idxs, pred_grp_start,
                                          pred_grp_len, path));
      alive_pos++;
    }
  }
  return RDSI_SUCCESS;
}

// sets elt_idxs[cand_idx] = RDSI_NO_IDX in case of not passing preds
// intended to be passed scratch_elts from step_through_elt
// NOT the canonical matchset that will be returned from it
static rdsi_return_t one_elt_apply_preds(rdsi_index_t *index, uint32_t *elt_idxs,
                                  uint32_t cand_idx, uint32_t alive_pos,
                                  rdsipath_step_t step, bool *dead_idxs,
                                  uint32_t pred_grp_start,
                                  uint32_t pred_grp_len,
                                  rdsipath_stream_t *path) {
    uint32_t pred_end = (uint32_t)step.first_pred_offset + step.n_predicates;
    if (pred_grp_start == RDSI_NO_IDX || pred_grp_start >= pred_end || pred_grp_len == 0)
      return RDSI_SUCCESS;
    uint32_t cur_elt_pos = elt_idxs[cand_idx];
    rdsipath_predicate_t cur_pred;
    bool pass;

    // handle one pred block, calling loop goes *across* blocks
    // first one unconditionally (already returned if there aren't any)
    RDSI_RET_ON_ERR(do_one_pred(index, cur_elt_pos, alive_pos,
                                path->pred_table[pred_grp_start], *path,
                                &pass));

    // handle any chained onto the first one
    for (uint32_t j = 1; j < pred_grp_len; j++) {
      cur_pred = path->pred_table[pred_grp_start + j];
      if (cur_pred.chain_op == PATHOR) {
        if (pass) {
          break;
        }
        RDSI_RET_ON_ERR(do_one_pred(index, cur_elt_pos, alive_pos,
                                    cur_pred, *path, &pass));
      } else if (cur_pred.chain_op == PATHAND) {
        if (pass) {
          RDSI_RET_ON_ERR(do_one_pred(index, cur_elt_pos, alive_pos,
                                      cur_pred, *path, &pass));
        }
      } else {
        return RDSI_UNSUPPORTED_ERR;
      }
      }
    if (!pass) {
      elt_idxs[cand_idx] = RDSI_NO_IDX;
      dead_idxs[cand_idx] = true;
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t do_one_pred(rdsi_index_t *index, uint32_t elt_pos,
                          uint32_t alive_pos,
                          rdsipath_predicate_t cur_pred, rdsipath_stream_t path, bool *pass_out) {
  bool pass = false;
  switch (cur_pred.op) {
  case PATHPOS: {
    // one-based indexing over candidates entering this [] block alive
    pass = (int64_t)(alive_pos + 1) == cur_pred.rhs.num_val;
    break;
  }
  case PATHEXIST: {
    pass = rdsi_first_match(index, elt_pos, cur_pred.lhs, path) != RDSI_NO_IDX;
    break;
  }
  default: {
    RDSI_RET_ON_ERR(apply_comp_predicate(index, elt_pos, cur_pred, path, &pass));
    break;
  }
  }
  *pass_out = pass;
  return RDSI_SUCCESS;
}

static rdsi_return_t elt_full_subtree_bfs(rdsi_index_t *index, rdsi_matchset_t ms_in,
                                          bool *seen, uint32_t **desc_idxs_p,
                                          uint32_t *n_idxs_out) {
    rdsi_table_extent_t desc_ext = {0, 0};
    rdsi_return_t failure;

    RDSI_MAYBE_GROW(*desc_idxs_p, desc_ext, ms_in.elts.n_used, 1024, failure);
    RDSI_RET_ON_ERR(failure);
    for (uint32_t i = 0; i < ms_in.elts.n_used; i++) {
        uint32_t seed = ms_in.elt_idxs[i];
        if (seen) {
            if (seen[seed]) continue;
            seen[seed] = true;
        }
        (*desc_idxs_p)[desc_ext.n_used] = seed;
        desc_ext.n_used++;
    }

    // desc_ext.n_used is being dynamically grown within the loop here
    // so we won't be done until we've gathered all the descendents
    for (uint32_t i = 0; i < desc_ext.n_used; i++) {
        uint32_t cur_idx = (*desc_idxs_p)[i];
        rdsi_elt_row_t tmpelt = index->elt_table.elt_table[cur_idx];
        if (tmpelt.n_kids > 0 && tmpelt.first_elt_idx != RDSI_NO_IDX) {
            RDSI_MAYBE_GROW(*desc_idxs_p, desc_ext, tmpelt.n_kids, 1024, failure);
            RDSI_RET_ON_ERR(failure);
            for (uint32_t j = 0; j < tmpelt.n_kids; j++) {
                uint32_t child_idx = tmpelt.first_elt_idx + j;
                if (seen) {
                    if (seen[child_idx]) continue;
                    seen[child_idx] = true;
                }
                (*desc_idxs_p)[desc_ext.n_used] = child_idx;
                desc_ext.n_used++;
            }
        }
        if (tmpelt.n_attrib > 0 && tmpelt.first_attr_elt_idx != RDSI_NO_IDX) {
            RDSI_MAYBE_GROW(*desc_idxs_p, desc_ext, tmpelt.n_attrib, 1024, failure);
            RDSI_RET_ON_ERR(failure);
            for (uint32_t j = 0; j < tmpelt.n_attrib; j++) {
                uint32_t attr_idx = tmpelt.first_attr_elt_idx + j;
                if (seen) {
                    if (seen[attr_idx]) continue;
                    seen[attr_idx] = true;
                }
                (*desc_idxs_p)[desc_ext.n_used] = attr_idx;
                desc_ext.n_used++;
            }
        }
    }
    *n_idxs_out = desc_ext.n_used;
    return RDSI_SUCCESS;
}

static rdsi_return_t elt_full_subtree(rdsi_index_t *index, rdsi_matchset_t ms_in,
                               rdsipath_stream_t path, rdsipath_step_t step,
                               bool *seen, rdsi_matchset_t *ms_out) {
    if (ms_in.elts.n_used == 0) return RDSI_SUCCESS;
    bool *bfs_seen = (ms_in.elts.n_used > 1) ? seen : NULL;
    uint32_t *desc_idxs = NULL;
    uint32_t n_idxs = 0;
    rdsi_return_t failure = elt_full_subtree_bfs(index, ms_in, bfs_seen, &desc_idxs, &n_idxs);
    RDSI_FREE_RET_ON_ERR(desc_idxs, failure);

    rdsipath_step_t next_step = step;
    next_step.axis = CHILD;
    bool *parent_seen = NULL;
    if (next_step.n_names == 1 &&
        path.name_table[next_step.first_name_offset].type == RDSI_PARENT && seen) {
        if (bfs_seen) memset(seen, 0, index->elt_table.extent.n_used * sizeof(bool));
        parent_seen = seen;
    }

    for (uint32_t i = 0; i < n_idxs; i++) {
        failure = step_through_elt(index, desc_idxs[i], next_step, path, parent_seen, ms_out);
        RDSI_FREE_RET_ON_ERR(desc_idxs, failure);
    }

    free(desc_idxs);
    return RDSI_SUCCESS;
}

// we can assume the predicate is on an allowed @@field or
// allowed @attr (currently none), bad ones are caught in
// the rdsipath parsing step. 

static rdsi_return_t apply_comp_predicate(rdsi_index_t *index, uint32_t elt_idx,
                         rdsipath_predicate_t pred, rdsipath_stream_t path, bool *out) {
switch(pred_cmp_to_valtype(pred.cmp_field)) {
    case STRINGVAL: return pred_string_comp(index, elt_idx, pred, path, out);
    case BOOLVAL: return pred_bool_comp(index, elt_idx, pred, out);
    case NUMVAL: return pred_num_comp(index, elt_idx, pred, out);
    default: return RDSI_FORMAT_ERR;
    }
    return RDSI_SUCCESS; // never reached
}

static rdsi_return_t pred_string_comp(rdsi_index_t *index, uint32_t elt_idx,
                     rdsipath_predicate_t pred, rdsipath_stream_t path, bool *out) {
    uint32_t val_len = pred.rhs.len;
    
    // non string value or non-equality-based comparisons are
    // errors at this point
     if (pred.rhs.type != STRINGVAL ||
         !(pred.op == PATHEQUAL || pred.op == PATHNEQUAL)) 
         return RDSI_FORMAT_ERR;
    if (pred.cmp_field == PRED_TYPE) {
        // empty string value isn't valid for @@type comparisons
        if (val_len == 0) {
            return RDSI_FORMAT_ERR;
        }
        uint32_t sxptype = RDS_SXPTYPE(index->elt_table.elt_table[elt_idx].packed_flags);
        uint32_t sxpstrlen = rds_sxptype_strlen(sxptype);
        int cmpres;
        // this catches the not real sexp type case.
        if (sxpstrlen != pred.rhs.len) {
            *out = pred.op == PATHNEQUAL;
            return RDSI_SUCCESS;
        }
        // rds_type_to_sxpstr won't return NULL here
        // above would have triggered already
        cmpres = strncmp(
            rds_type_to_sxpstr(sxptype),
            path.stream + pred.rhs.start,
            (size_t) pred.rhs.len
        );

        *out = (pred.op == PATHEQUAL && cmpres == 0) ||
               (pred.op == PATHNEQUAL && cmpres != 0);
        return RDSI_SUCCESS;
    } else if (pred.cmp_field == PRED_CLASS) {
        uint32_t n_cls = 0;
        const rdsi_name_row_t *cls_rows = rdsi_lookup_elt_class(index, elt_idx, &n_cls);
        bool matched = false;
        const char *rhs = path.stream + pred.rhs.start;
        for (uint32_t i = 0; i < n_cls; i++) {
            rdsi_name_row_t row = cls_rows[i];
            // Skip NA_character_ (str_nbytes == -1) so it never matches.
            if (row.str_nbytes < 0 || (uint32_t)row.str_nbytes != val_len)
                continue;
            if (val_len == 0) {
                matched = true;
                break;
            }
            if (!rdsi_valid_pool_slice(row.str_offset, row.str_nbytes,
                                       index->string_pool.pool_nbytes))
                continue;
            if (memcmp(index->string_pool.pool + row.str_offset, rhs, val_len) == 0) {
                matched = true;
                break;
            }
        }
        *out = (pred.op == PATHEQUAL) ? matched : !matched;
        return RDSI_SUCCESS;
    } // additional future supported string fields/attrs  add else if's here
    return RDSI_FORMAT_ERR;
}

static inline int64_t elt_field_attrib_val(rdsi_index_t *index, uint32_t elt_idx, rdsi_pred_cmp_t field) {
    rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
    switch (field) {
        case PRED_LENGTH:    return (int64_t) elt_row.length;
        case PRED_N_KIDS:    return (int64_t) elt_row.n_kids;
        case PRED_N_ATTRIB:  return (int64_t) elt_row.n_attrib;
        case PRED_NBYTES:    return (int64_t) (elt_row.body_end_voffset - elt_row.start_voffset);
        case PRED_IS_OBJ:    return (int64_t) (RDS_ISOBJ(elt_row.packed_flags));
        case PRED_IS_S4:     return (int64_t) (RDS_ISS4(elt_row.packed_flags));
        default:
            return INT64_MIN;
    }
}
static inline rdsi_return_t pred_num_comp(rdsi_index_t *index, uint32_t elt_idx, rdsipath_predicate_t pred, bool *out) {
    if (pred.rhs.type != NUMVAL) return RDSI_FORMAT_ERR;
    int64_t elt_val = elt_field_attrib_val(index, elt_idx, pred.cmp_field);
    if (elt_val == INT64_MIN) return RDSI_FORMAT_ERR;
    switch (pred.op) {
        case PATHEQUAL:   {*out = elt_val == pred.rhs.num_val; return RDSI_SUCCESS;}
        case PATHNEQUAL:  {*out = elt_val != pred.rhs.num_val; return RDSI_SUCCESS;}
        case PATHLEQTHAN: {*out = elt_val <= pred.rhs.num_val; return RDSI_SUCCESS;}
        case PATHGEQTHAN: {*out = elt_val >= pred.rhs.num_val; return RDSI_SUCCESS;}
        case PATHLTHAN:   {*out = elt_val < pred.rhs.num_val; return RDSI_SUCCESS;}
        case PATHGRTHAN:  {*out = elt_val > pred.rhs.num_val; return RDSI_SUCCESS;}
        default:          return RDSI_FORMAT_ERR;
    }
    return RDSI_FORMAT_ERR; // never reached
}


static rdsi_return_t pred_bool_comp(rdsi_index_t *index, uint32_t elt_idx, rdsipath_predicate_t pred, bool *out) {
    if (!(pred.op == PATHEQUAL || pred.op == PATHNEQUAL)) return RDSI_FORMAT_ERR;
    // Change this to add TRUE/FALSE alias support
    return pred_num_comp(index, elt_idx, pred, out);
}

rdsi_return_t rdsi_resolve_start_elts(rdsi_index_t *index, const char *rdsipath, rdsi_matchset_t *matches_out) {
  if (!index || !matches_out) return RDSI_UNSUPPORTED_ERR;
  if (!rdsipath) {
    if (index->elt_table.extent.n_used == 0) return RDSI_FORMAT_ERR;
    rdsi_return_t failure;
    RDSI_TABLE_PUSH(matches_out->elt_idxs, matches_out->elts, 0, 16, failure);
    return failure;
  }
  return apply_rdsipath(index, rdsipath, matches_out);
}

//get the list of valid element aboslute rdripath addresses (no wildcares)
static rdsi_return_t all_elt_paths_inner(rdsi_index_t *index, uint32_t cur_idx, rdsi_string_pool_t *path_pool, int64_t path_in_nbytes, char *path_scratch, uint32_t depth, uint32_t max_depth, bool *seen);

static rdsi_return_t all_elt_paths_from_matches(rdsi_index_t *index, const rdsi_matchset_t *matches, uint32_t max_depth, bool *seen, rdsi_string_pool_t *prefix_pool, rdsi_string_pool_t *pool_out) {
  char scratch[4096]; // maximum allowed path length
  for (uint32_t m = 0; m < matches->elts.n_used; m++) {
    uint32_t start_idx = (uint32_t)matches->elt_idxs[m];
    if (!rdsi_valid_idx_0base(start_idx, index->elt_table.extent.n_used)) return RDSI_FORMAT_ERR;

    prefix_pool->pool_nbytes = 0;
    RDSI_RET_ON_ERR(rdsi_resolve_elt_path(index, start_idx, prefix_pool));
    if (prefix_pool->pool_nbytes < 0 || prefix_pool->pool_nbytes >= (int64_t)sizeof(scratch)) return RDSI_FORMAT_ERR;

    int64_t prefix_len = prefix_pool->pool_nbytes;
    memcpy(scratch, prefix_pool->pool, (size_t)prefix_len);
    scratch[prefix_len] = '\0';

    if (!seen[start_idx]) {
      seen[start_idx] = true;
      offset out;
      RDSI_RET_ON_ERR(rdsi_pool_append(pool_out, scratch, prefix_len + 1, &out));
    }

    if (max_depth > 0) {
      rdsi_elt_row_t start_row = index->elt_table.elt_table[start_idx];
      int64_t child_prefix_len = (start_idx == 0) ? 0 : prefix_len;
      if (start_row.first_elt_idx != RDSI_NO_IDX) {
        for (uint32_t i = 0; i < start_row.n_kids; i++) {
          RDSI_RET_ON_ERR(all_elt_paths_inner(index, start_row.first_elt_idx + i, pool_out, child_prefix_len, scratch, 1, max_depth, seen));
        }
      }
    }
  }
  return RDSI_SUCCESS;
}

rdsi_return_t rdsi_all_elt_paths(rdsi_index_t *index, const char *rdsipath, uint32_t max_depth, rdsi_string_pool_t *pool_out) {
  if (!pool_out || !index) return RDSI_UNSUPPORTED_ERR;
  rdsi_matchset_t matches = {0};
  RDSI_FREE_RET_ON_ERR(matches.elt_idxs, rdsi_resolve_start_elts(index, rdsipath, &matches));
  if (matches.elts.n_used == 0) {
    free(matches.elt_idxs);
    return RDSI_SUCCESS;
  }

  bool *seen = calloc(index->elt_table.extent.n_used, sizeof(bool));
  if (!seen) {
    free(matches.elt_idxs);
    return RDSI_MEM_ERR;
  }
  rdsi_string_pool_t prefix_pool = {0};
  rdsi_return_t rc = all_elt_paths_from_matches(index, &matches, max_depth, seen, &prefix_pool, pool_out);
  rdsi_pool_free(&prefix_pool);
  free(seen);
  free(matches.elt_idxs);
  return rc;
}

static rdsi_return_t all_elt_paths_inner(rdsi_index_t *index, uint32_t cur_idx, rdsi_string_pool_t *path_pool, int64_t path_in_nbytes, char *path_scratch, uint32_t depth, uint32_t max_depth, bool *seen) {
  if (!rdsi_valid_idx_0base(cur_idx, index->elt_table.extent.n_used))  return RDSI_FORMAT_ERR;
  rdsi_elt_row_t elt_row = index->elt_table.elt_table[cur_idx];

  // we don't need to re-zero path_scratch because we always want the first k bytes
  // and we track k, don't care about garbage after we stop
  // format_elt_label with path_style=true already emits the leading '/'.
  int fmtret = format_elt_label(index, cur_idx, true,
                                path_scratch + path_in_nbytes,
                                (size_t)(4096 - path_in_nbytes));
  if (fmtret < 0 || (int64_t)fmtret >= 4096 - path_in_nbytes)
    return RDSI_FORMAT_ERR;
  int64_t next_len = path_in_nbytes + (int64_t)fmtret;
  path_scratch[next_len] = '\0';
  if (!seen[cur_idx]) {
    seen[cur_idx] = true;
    offset out;
    RDSI_RET_ON_ERR(rdsi_pool_append(path_pool, path_scratch, next_len + 1, &out));
  }
  if (depth < max_depth && elt_row.first_elt_idx != RDSI_NO_IDX) {
    for (uint32_t i = 0; i < elt_row.n_kids; i++) {
      RDSI_RET_ON_ERR(all_elt_paths_inner(index, elt_row.first_elt_idx + i, path_pool, next_len, path_scratch, depth + 1, max_depth, seen));
    }
  }
  return RDSI_SUCCESS;
}

