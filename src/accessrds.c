#include "indexrds.h"
#include <stdint.h>

static rdsi_return_t traverse_step(rdsi_index_t *index, rdsi_matchset_t ms_in,
                                   rdsipath_step_t step, rdsipath_stream_t path,
                                   rdsi_matchset_t *result);

// apply step to a single elt_pos to get matches starting at that element
static rdsi_return_t step_through_elt(rdsi_index_t *index, uint32_t elt_pos,
                                      rdsipath_step_t step, rdsipath_stream_t path,
                                      rdsi_matchset_t *ms_out);

static rdsi_return_t append_matchset(rdsi_matchset_t src, rdsi_matchset_t *dst);

static rdsi_return_t elt_full_subtree(rdsi_index_t *index, uint32_t elt_pos,
                                      rdsipath_stream_t path, rdsipath_step_t step,
                                      rdsi_matchset_t *ms_out);

static bool rdsipath_name_match(rdsi_index_t *index, uint32_t elt_idx, uint32_t i,
                                rdsipath_name_t targ, rdsipath_stream_t path);

static rdsi_return_t do_one_pred(rdsi_index_t *index, uint32_t elt_pos, uint32_t cand_idx,
                                 rdsipath_predicate_t cur_pred, rdsipath_stream_t path, bool *pass_out);

static rdsi_return_t one_elt_apply_preds(rdsi_index_t *index, uint32_t *elt_idxs,
                                         uint32_t cand_idx, rdsipath_step_t step,
                                         rdsipath_stream_t *path);

static int apply_comp_predicate(rdsi_index_t *index, uint32_t elt_idx,
                                rdsipath_predicate_t pred, rdsipath_stream_t path, bool *out);
static int pred_string_comp(rdsi_index_t *index, uint32_t elt_idx,
                            rdsipath_predicate_t pred, rdsipath_stream_t path, bool *out);
static inline int64_t elt_field_attrib_val(rdsi_index_t *index, uint32_t elt_idx,
                                           rdsi_pred_cmp_t field);
static inline int pred_num_comp(rdsi_index_t *index, uint32_t elt_idx,
                                rdsipath_predicate_t pred, bool *out);
static int pred_bool_comp(rdsi_index_t *index, uint32_t elt_idx,
                          rdsipath_predicate_t pred, bool *out);

rdsi_return_t apply_rdsipath(rdsi_index_t *index, const char *path_str,
                             rdsi_matchset_t *ms_out) {
  if (!index || !path_str || !ms_out || index->elt_table.n_elts == 0)
    return RDSI_FORMAT_ERR;

  rdsipath_stream_t *path = rdsipath_stream_init(path_str);
  if (!path) return RDSI_MEM_ERR;
  if (rdsipath_parse(path) != 0) {
    rdsipath_free_stream(path);
    return RDSI_FORMAT_ERR;
  }

  rdsi_matchset_t cur = {0};
  rdsi_return_t failure;
  RDSI_MAYBE_GROW(cur.elt_idxs, cur.n_elts, cur.max_elts, 1, 16, failure);
  if (failure != RDSI_SUCCESS) {
    rdsipath_free_stream(path);
    return failure;
  }
  cur.elt_idxs[0] = 0;
  cur.n_elts = 1;

  for (uint32_t i = 0; i < path->nsteps; i++) {
    rdsi_matchset_t next = {0};
    failure = traverse_step(index, cur, path->step_table[i], *path, &next);
    free(cur.elt_idxs);
    if (failure != RDSI_SUCCESS) {
      free(next.elt_idxs);
      rdsipath_free_stream(path);
      return failure;
    }
    cur = next;
    if (cur.n_elts == 0) break;
  }

  rdsipath_free_stream(path);
  *ms_out = cur;
  return RDSI_SUCCESS;
}

static rdsi_return_t traverse_step(rdsi_index_t *index, rdsi_matchset_t ms_in,
                            rdsipath_step_t step, rdsipath_stream_t path,
                            rdsi_matchset_t *result) {
  rdsi_matchset_t scratch = {0};
  for (uint32_t i = 0; i < ms_in.n_elts; i++) {
    RDSI_ON_ERR_FREE_RET(scratch.elt_idxs,
                         step_through_elt(index, ms_in.elt_idxs[i], step, path, &scratch));
    if (scratch.n_elts) {
      RDSI_ON_ERR_FREE_RET(scratch.elt_idxs, append_matchset(scratch, result));
    }
    scratch.n_elts = 0;
  }
  free(scratch.elt_idxs);
  return RDSI_SUCCESS;
}

static rdsi_return_t append_matchset(rdsi_matchset_t src, rdsi_matchset_t *dst) {
    rdsi_return_t failure;
    RDSI_MAYBE_GROW(dst->elt_idxs, dst->n_elts, dst->max_elts, src.n_elts, 512, failure);
    if (failure) return failure;
    for (uint32_t i = 0; i < src.n_elts; i++) {
        dst->elt_idxs[dst->n_elts] = src.elt_idxs[i];
        dst->n_elts++;
    }
    return RDSI_SUCCESS;
}

static inline rdsi_ref_row_t *rdsi_attr_tag_ref(rdsi_index_t *index, uint32_t attr_elt_idx) {
    uint32_t tag_ref = index->elt_table.elt_table[attr_elt_idx].attr_tag_ref_idx;
    if (tag_ref == RDSI_NO_IDX)
        return NULL;
    return &index->ref_table.ref_table[tag_ref - 1];
}

static rdsi_return_t step_through_elt(rdsi_index_t *index, uint32_t elt_pos,
                               rdsipath_step_t step, rdsipath_stream_t path,
                               rdsi_matchset_t *ms_out) {
    if (step.axis == DESCENDENT) {
      return elt_full_subtree(index, elt_pos, path, step, ms_out);
    }
    rdsi_return_t failure;
    uint32_t scratch_max = 16;
    uint32_t *scratch_elts = calloc(scratch_max, sizeof(uint32_t));
    uint32_t scratch_n = 0;
    if (!scratch_elts)
      return RDSI_MEM_ERR;

    if (step.name.type == RDSI_HERE) {
        scratch_elts[scratch_n] = elt_pos;
        scratch_n++;
    } else if (step.name.type == RDSI_PARENT) {
        uint32_t parent = index->elt_table.elt_table[elt_pos].parent_idx;
        if (parent != RDSI_NO_IDX) {
            scratch_elts[scratch_n] = parent;
            scratch_n++;
        }
    } else { // RDSI_NAME, RDSI_WILDCARD, RDSI_NO_NAME
      rdsi_elt_row_t cur_elt = index->elt_table.elt_table[elt_pos];
      bool ated = (step.name.num_ats == 1);
      bool need_name = (step.name.type == RDSI_NAME);
      uint32_t base_idx =
          ated ? cur_elt.first_attr_elt_idx : cur_elt.first_elt_idx;
      uint32_t ntocheck = ated ? cur_elt.n_attrib : cur_elt.n_kids;
      bool missing_names =
          !ated && need_name && cur_elt.first_names_idx == RDSI_NO_IDX;

      // no possible matches here
      if (ntocheck == 0 || base_idx == RDSI_NO_IDX || missing_names) {
        free(scratch_elts);
        return RDSI_SUCCESS;
      }

      bool name_pass;
      // we have candidate(s)

      for (uint32_t i = 0; i < ntocheck; i++) {
        if (!need_name) {
          name_pass = true;
        } else {
          name_pass = rdsipath_name_match(index, elt_pos, i, step.name, path);
        }
        if (name_pass) {
          // all candidates pass here, will be trimmed by predicate(s)
          RDSI_MAYBE_GROW(scratch_elts, scratch_n, scratch_max, 1, 256, failure);
          RDSI_ON_ERR_FREE_RET(scratch_elts, failure);
          scratch_elts[scratch_n] = base_idx + i;
          scratch_n++;
        }
      }
    }
    if (scratch_n == 0) {
      free(scratch_elts);
      return RDSI_SUCCESS;
    }
    // predicates
    if (step.n_predicates > 0) {
      for (uint32_t i = 0; i < scratch_n; i++) {
        RDSI_ON_ERR_FREE_RET(scratch_elts,
                             one_elt_apply_preds(index, scratch_elts, i, step, &path));
      }
    }

    RDSI_MAYBE_GROW(ms_out->elt_idxs, ms_out->n_elts, ms_out->max_elts,
                    scratch_n, 512, failure);
    RDSI_ON_ERR_FREE_RET(scratch_elts, failure);
    for (uint32_t i = 0; i < scratch_n; i++) {
      if (scratch_elts[i] == RDSI_NO_IDX) continue;
      ms_out->elt_idxs[ms_out->n_elts] = scratch_elts[i];
      ms_out->n_elts++;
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
  if (ntocheck == 0 || base_idx == RDSI_NO_IDX || 
    !need_name || (!ated && cur_elt.first_names_idx == RDSI_NO_IDX)) return RDSI_NO_IDX;
  for (uint32_t i = 0; i < ntocheck; i++) {
    if (rdsipath_name_match(index, elt_idx, i, targ, path)) {
      return base_idx + i;
    }
  }
  return RDSI_NO_IDX;
}

// sets elt_idxs[cand_idx] = RDSI_NO_IDX in case of not passing preds
// intended to be passed scratch_elts from step_through_elt
// NOT the canonical matchset that will be returned from it
static rdsi_return_t one_elt_apply_preds(rdsi_index_t *index, uint32_t *elt_idxs,
                                  uint32_t cand_idx, rdsipath_step_t step,
                                  rdsipath_stream_t *path) {
    uint32_t npreds = step.n_predicates;
    uint32_t pred_idx = step.first_pred_offset;
    if (npreds == 0 || pred_idx == RDSI_NO_IDX)
      return RDSI_SUCCESS;
    uint32_t cur_elt_pos = elt_idxs[cand_idx];
    rdsipath_predicate_t cur_pred;

    uint32_t pred_grp_len = 0;
    uint32_t pred_grp_start = pred_idx;
    bool pass;

    uint32_t i = 0;
    rdsi_return_t err;
    while (pred_grp_start + pred_grp_len < pred_idx + npreds) {
      pred_grp_start = pred_idx + i;
      err = do_one_pred(index, cur_elt_pos, cand_idx, path->pred_table[pred_idx + i], *path, &pass);
      if (err != RDSI_SUCCESS) return err;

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
          err = do_one_pred(index, cur_elt_pos, cand_idx, cur_pred, *path, &pass);
          if (err != RDSI_SUCCESS) return err;
        } else if (cur_pred.chain_op == PATHAND) {
          if (pass) {
            err = do_one_pred(index, cur_elt_pos, cand_idx, cur_pred, *path, &pass);
            if (err != RDSI_SUCCESS) return err;
          }
        } else {
          return RDSI_UNSUPPORTED_ERR;
        }
      }
      if (!pass) break;
      i += pred_grp_len;
    }
    if (!pass)
      elt_idxs[cand_idx] = RDSI_NO_IDX;
    return RDSI_SUCCESS;
}

static rdsi_return_t do_one_pred(rdsi_index_t *index, uint32_t elt_pos, uint32_t cand_idx,
                          rdsipath_predicate_t cur_pred, rdsipath_stream_t path, bool *pass_out) {
  bool pass = false;
  switch (cur_pred.op) {
  case PATHPOS: {
    // one-based indexing
    pass = (int64_t)(cand_idx + 1) == cur_pred.rhs.num_val;
    break;
  }
  case PATHEXIST: {
    pass = rdsi_first_match(index, elt_pos, cur_pred.lhs, path) != RDSI_NO_IDX;
    break;
  }
  default: {
    if (apply_comp_predicate(index, elt_pos, cur_pred, path, &pass) != 0)
      return RDSI_FORMAT_ERR;
    break;
  }
  }
  *pass_out = pass;
  return RDSI_SUCCESS;
}

static rdsi_return_t elt_full_subtree(rdsi_index_t *index, uint32_t elt_pos,
                               rdsipath_stream_t path, rdsipath_step_t step,
                               rdsi_matchset_t *ms_out) {
    uint32_t *desc_idxs = NULL;
    uint32_t n_idxs = 0;
    uint32_t max_idxs = 0;
    uint32_t cur_idx = elt_pos;
    rdsi_return_t failure;
    rdsi_elt_row_t tmpelt = {0};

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

    for (uint32_t i = 0; i < n_idxs; i++) {
        failure = step_through_elt(index, desc_idxs[i], next_step, path, ms_out);
        RDSI_ON_ERR_FREE_RET(desc_idxs, failure);
    }

    free(desc_idxs);
    return RDSI_SUCCESS;
}

// we can assume the predicate is on an allowed @@field or
// allowed @attr (currently none), bad ones are caught in
// the rdsipath parsing step. 

static int apply_comp_predicate(rdsi_index_t *index, uint32_t elt_idx,
                         rdsipath_predicate_t pred, rdsipath_stream_t path, bool *out) {
switch(pred_cmp_to_valtype(pred.cmp_field)) {
    case STRINGVAL: return pred_string_comp(index, elt_idx, pred, path, out);
    case BOOLVAL: return pred_bool_comp(index, elt_idx, pred, out);
    case NUMVAL: return pred_num_comp(index, elt_idx, pred, out);
    default: return -1;    
    }
    return 0; // never reached
}

static int pred_string_comp(rdsi_index_t *index, uint32_t elt_idx,
                     rdsipath_predicate_t pred, rdsipath_stream_t path, bool *out) {
    uint32_t val_len = pred.rhs.len;
    
    // non string value or non-equality-based comparisons are
    // errors at this point
     if (pred.rhs.type != STRINGVAL ||
         !(pred.op == PATHEQUAL || pred.op == PATHNEQUAL)) 
         return -1;
    if (pred.cmp_field == PRED_TYPE) {
        // empty string value isn't valid for @@type comparisons
        if (val_len == 0) {
            return -1;
        }
        uint32_t sxptype = RDS_SXPTYPE(index->elt_table.elt_table[elt_idx].packed_flags);
        uint32_t sxpstrlen = rds_sxptype_strlen(sxptype);
        int cmpres;
        // this catches the not real sexp type case.
        if (sxpstrlen != pred.rhs.len) {
            *out = pred.op == PATHNEQUAL;
            return 0;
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
        return 0;
    } // additional future supported string fields/attrs  add else if's here
    return -1;
}

static inline int64_t elt_field_attrib_val(rdsi_index_t *index, uint32_t elt_idx, rdsi_pred_cmp_t field) {
    rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
    switch (field) {
        case PRED_LENGTH:    return (int64_t) elt_row.length;
        case PRED_N_KIDS:    return (int64_t) elt_row.n_kids;
        case PRED_N_ATTRIB:  return (int64_t) elt_row.n_attrib;
        case PRED_NBYTES:    return (int64_t) (elt_row.payload_end_voffset - elt_row.payload_start_voffset);
        case PRED_IS_OBJ:    return (int64_t) (RDS_ISOBJ(elt_row.packed_flags));
        case PRED_IS_S4:     return (int64_t) (RDS_ISS4(elt_row.packed_flags));
        default:
            return INT64_MIN;
    }
}
static inline int pred_num_comp(rdsi_index_t *index, uint32_t elt_idx, rdsipath_predicate_t pred, bool *out) {
    if (pred.rhs.type != NUMVAL) return -1;
    int64_t elt_val = elt_field_attrib_val(index, elt_idx, pred.cmp_field);
    if (elt_val == INT64_MIN) return -1;
    switch (pred.op) {
        case PATHEQUAL:   {*out = elt_val == pred.rhs.num_val; return 0;}
        case PATHNEQUAL:  {*out = elt_val != pred.rhs.num_val; return 0;}
        case PATHLEQTHAN: {*out = elt_val <= pred.rhs.num_val; return 0;}
        case PATHGEQTHAN: {*out = elt_val >= pred.rhs.num_val; return 0;}
        case PATHLTHAN:   {*out = elt_val < pred.rhs.num_val; return 0;}
        case PATHGRTHAN:  {*out = elt_val > pred.rhs.num_val; return 0;}
        default:          return -1;
    }
    return -1; // never reached
}


static int pred_bool_comp(rdsi_index_t *index, uint32_t elt_idx, rdsipath_predicate_t pred, bool *out) {
    if (!(pred.op == PATHEQUAL || pred.op == PATHNEQUAL)) return -1;
    // Change this to add TRUE/FALSE alias support
    return pred_num_comp(index, elt_idx, pred, out);
}


