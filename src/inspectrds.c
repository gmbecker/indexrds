// C-only framework for inspecting an RDS/RData index: formatting element
// labels, resolving canonical RDSI-Paths, and rendering str-lite summaries.
//
// R interface for use with .Call is in R_indexrds.c.
#include "indexrds.h"

static void format_bytes(uint64_t nbytes, char *buf, size_t buf_len) {
  if (nbytes < 1024u) {
    snprintf(buf, buf_len, "%llu B", (unsigned long long)nbytes);
  } else if (nbytes < 1024u * 1024u) {
    snprintf(buf, buf_len, "%.1f KB", (double)nbytes / 1024.0);
  } else if (nbytes < 1024ULL * 1024ULL * 1024ULL) {
    snprintf(buf, buf_len, "%.1f MB", (double)nbytes / (1024.0 * 1024.0));
  } else {
    snprintf(buf, buf_len, "%.2f GB",
             (double)nbytes / (1024.0 * 1024.0 * 1024.0));
  }
}

static rdsi_return_t pool_puts(rdsi_string_pool_t *out, const char *s) {
  offset off;
  return rdsi_pool_append(out, s, (int64_t)strlen(s), &off);
}

static rdsi_return_t pool_depth_guides(rdsi_string_pool_t *out,
                                       uint32_t depth) {
  if (depth > 0) {
    RDSI_RET_ON_ERR(pool_puts(out, " "));
    for (uint32_t d = 1; d < depth; d++) {
      RDSI_RET_ON_ERR(pool_puts(out, ".. "));
    }
  }
  return RDSI_SUCCESS;
}

char quote_char(const char *nm, int32_t len) {
  if (len < 0 || !nm) return (char) -1;
  if((len == 0) ||
  (len == 1 && nm[0] == '.')  ||
      (len == 2 && strncmp(nm, "..",2) == 0) ) return '\"';
  bool seen_nonname = false;
  bool seen_squote = false;
  bool seen_dquote = false;
  for (int32_t i =0; i < len; i++) {
    if (!is_name_char(nm[i])) {
      seen_nonname = true;
      if (nm[i] == '\'') seen_squote = true;
      else if (nm[i] == '\"') seen_dquote = true;
    }
  }
  if (seen_nonname) {
    if (seen_squote && seen_dquote) return (char) -1;
    else if (seen_dquote) return '\'';
    else return '"';
  }
  return (char) 0;
}

int format_elt_label(const rdsi_index_t *index, uint32_t elt_idx,
                     bool path_style, char *buf, size_t buf_cap) {
  rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
  bool is_attr = (elt_row.attr_tag_ref_idx != RDSI_NO_IDX);

  if (is_attr && !rdsi_valid_idx_1base(elt_row.attr_tag_ref_idx,
                                       index->ref_table.extent.n_used))
    return -1;
  if (!is_attr && elt_row.parent_idx == RDSI_NO_IDX) {
    if (!path_style) return snprintf(buf, buf_cap, "ROOT");
    if (buf && buf_cap > 0) buf[0] = '\0';
    return 0;
  }
  if (!is_attr && elt_row.parent_idx >= index->elt_table.extent.n_used)
    return -1;

  uint32_t dup_name_pos = 0;
  const char *prefix = is_attr ? (path_style ? "/@" : "- @")
                               : (path_style ? "/" : "$ ");
  rdsi_pool_slice_t name = is_attr ? rdsi_lookup_attr_name(index, elt_idx)
                                   : rdsi_lookup_elt_name(index, elt_idx, &dup_name_pos);
  char qchar = quote_char(name.ptr, name.len);
  if (is_attr && !path_style && name.ptr && qchar == (char)-1) {
    qchar = (char)0;
  }

  int ret = -1;
  if (name.ptr && qchar != (char)-1) {
    char qstr[2] = {qchar, '\0'};
    char dedup[16];
    if (dup_name_pos == 0 || !path_style) {
      dedup[0] = '\0';
    } else {
      snprintf(dedup, sizeof(dedup), "[%u]", dup_name_pos);
    }

    ret = snprintf(buf, buf_cap, "%s%s%.*s%s%s", prefix, qstr,
                   (int)name.len, name.ptr, qstr, dedup);
  } else if (is_attr) {
    // !name.ptr or qchar == -1 i.e., unnamed or error
    // determining quote character.
    if (!path_style) {
      ret = snprintf(buf, buf_cap, "%s<unnamed>", prefix);
    } else if (elt_row.parent_idx < index->elt_table.extent.n_used) {
      rdsi_elt_row_t parent_row = index->elt_table.elt_table[elt_row.parent_idx];
      if (parent_row.first_attr_elt_idx != RDSI_NO_IDX &&
          elt_idx >= parent_row.first_attr_elt_idx) {
        ret = snprintf(buf, buf_cap, "%s*[%u]", prefix,
                       (elt_idx - parent_row.first_attr_elt_idx) + 1);
      }
    }
  } else {
    // grab parent elt and emit positional label.
    rdsi_elt_row_t parent_row = index->elt_table.elt_table[elt_row.parent_idx];
    if (parent_row.first_elt_idx != RDSI_NO_IDX) {
      ret = snprintf(buf, buf_cap, "%s[%u]", prefix,
                     (elt_idx - parent_row.first_elt_idx) + 1);
    } else {
      ret = snprintf(buf, buf_cap, "%s-", prefix);
    }
  }

  return ret;
}

static rdsi_return_t pool_elt_label(const rdsi_index_t *index, uint32_t elt_idx,
                                    bool path_style, rdsi_string_pool_t *out) {
  int need = format_elt_label(index, elt_idx, path_style, NULL, 0);
  if (need < 0) return RDSI_FORMAT_ERR;
  if (need == 0) return RDSI_SUCCESS;

  rdsi_return_t failure;
  RDSI_MAYBE_GROW_RAW(out->pool, out->pool_nbytes, out->max_pool_nbytes,
                      (int64_t)need + 1, 16000000, failure);
  RDSI_RET_ON_ERR(failure);
  int wrote = format_elt_label(index, elt_idx, path_style,
                               (char *)(out->pool + out->pool_nbytes),
                               (size_t)need + 1);
  if (wrote != need) return RDSI_FORMAT_ERR;
  out->pool_nbytes += need;
  return RDSI_SUCCESS;
}

static rdsi_return_t pool_elt_metadata(rdsi_elt_row_t elt_row,
                                       rdsi_string_pool_t *out) {
  uint32_t sxp = RDS_SXPTYPE(elt_row.packed_flags);
  const char *sxp_str = rds_type_to_sxpstr(sxp);
  if (!sxp_str)
    return RDSI_FORMAT_ERR;
  bool is_vec_type =
      (sxp == LGLSXP || sxp == INTSXP || sxp == REALSXP || sxp == CPLXSXP ||
       sxp == STRSXP || sxp == RAWSXP || sxp == VECSXP || sxp == EXPRSXP ||
       sxp == CHARSXP || sxp == SYMSXP);

  char size_buf[32];
  char tmp[128];
  format_bytes(elt_row.body_end_voffset - elt_row.start_voffset, size_buf,
               sizeof(size_buf));

  snprintf(tmp, sizeof(tmp), " [%s", sxp_str);
  RDSI_RET_ON_ERR(pool_puts(out, tmp));
  if (RDS_ISS4(elt_row.packed_flags)) {
    RDSI_RET_ON_ERR(pool_puts(out, ", S4"));
  } else if (RDS_ISOBJ(elt_row.packed_flags)) {
    RDSI_RET_ON_ERR(pool_puts(out, ", S3"));
  }
  if (is_vec_type || elt_row.length > 0) {
    snprintf(tmp, sizeof(tmp), ", len=%lld", (long long)elt_row.length);
    RDSI_RET_ON_ERR(pool_puts(out, tmp));
  }
  if (elt_row.n_kids > 0) {
    snprintf(tmp, sizeof(tmp), ", kids=%u", elt_row.n_kids);
    RDSI_RET_ON_ERR(pool_puts(out, tmp));
  }
  if (elt_row.n_attrib > 0) {
    snprintf(tmp, sizeof(tmp), ", attrs=%u", elt_row.n_attrib);
    RDSI_RET_ON_ERR(pool_puts(out, tmp));
  }
  snprintf(tmp, sizeof(tmp), "] (%s)\n", size_buf);
  return pool_puts(out, tmp);
}

static rdsi_return_t str_lite_inner(rdsi_index_t *index, uint32_t elt_idx,
                                    uint32_t max_depth, uint32_t depth,
                                    uint32_t max_kids,
                                    rdsi_string_pool_t *out) {
  if (depth > max_depth)
    return RDSI_SUCCESS;
  if (!index || !out || elt_idx >= index->elt_table.extent.n_used)
    return RDSI_FORMAT_ERR;

  rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
  char tmp[128];

  RDSI_RET_ON_ERR(pool_depth_guides(out, depth));
  RDSI_RET_ON_ERR(pool_elt_label(index, elt_idx, false, out));
  RDSI_RET_ON_ERR(pool_elt_metadata(elt_row, out));

  if (depth == max_depth) {
    if (elt_row.n_kids > 0 || elt_row.n_attrib > 0) {
      RDSI_RET_ON_ERR(pool_depth_guides(out, depth + 1));
      RDSI_RET_ON_ERR(pool_puts(out, "<truncated>\n"));
    }
    return RDSI_SUCCESS;
  }

  if (elt_row.n_kids > 0 && elt_row.first_elt_idx != RDSI_NO_IDX) {
    bool trunc = (max_kids > 0 && elt_row.n_kids > max_kids);
    uint32_t head_n = trunc ? (max_kids + 1) / 2 : elt_row.n_kids;
    uint32_t tail_n = trunc ? max_kids - head_n : 0;
    for (uint32_t i = 0; i < head_n; i++) {
      RDSI_RET_ON_ERR(str_lite_inner(index, elt_row.first_elt_idx + i,
                                     max_depth, depth + 1, max_kids, out));
    }
    if (trunc) {
      RDSI_RET_ON_ERR(pool_depth_guides(out, depth + 1));
      snprintf(tmp, sizeof(tmp), "<... %u more children ...>\n",
               elt_row.n_kids - max_kids);
      RDSI_RET_ON_ERR(pool_puts(out, tmp));
    }
    for (uint32_t i = elt_row.n_kids - tail_n; i < elt_row.n_kids; i++) {
      RDSI_RET_ON_ERR(str_lite_inner(index, elt_row.first_elt_idx + i,
                                     max_depth, depth + 1, max_kids, out));
    }
  }
  if (elt_row.n_attrib > 0 && elt_row.first_attr_elt_idx != RDSI_NO_IDX) {
    for (uint32_t j = 0; j < elt_row.n_attrib; j++) {
      RDSI_RET_ON_ERR(str_lite_inner(index, elt_row.first_attr_elt_idx + j,
                                     max_depth, depth + 1, max_kids, out));
    }
  }
  return RDSI_SUCCESS;
}

static inline const char *stale_idx_msg(rdsi_return_t code) {
  switch (code) {
  case RDSI_SUCCESS:
    return NULL;
  case RDSI_STALE_SIZE:
    return "[STALE INDEX (file size mismatch) - contents omitted]\n";
  case RDSI_STALE_MTIME:
    return "[STALE INDEX (file mtime mismatch) - contents omitted]\n";
  case RDSI_STALE_FPRINT:
    return "[STALE INDEX (file fingerprint mismatch) - contents omitted]\n";
  case RDSI_READ_ERR:
    return "[STALE INDEX (target file unreadable or missing) - contents omitted]\n";
  default:
    return "[STALE INDEX - contents omitted]\n";
  }
}

static rdsi_return_t str_lite_print_header(const rdsi_index_t *index,
                                           rdsi_string_pool_t *out,
                                           bool *is_fresh_out) {
  char size_buf[32];
  format_bytes(index->header.target_size, size_buf, sizeof(size_buf));
  RDSI_RET_ON_ERR(pool_puts(out, "RDSI for "));
  RDSI_RET_ON_ERR(
      pool_puts(out, index->filename ? index->filename : "<unknown>"));
  RDSI_RET_ON_ERR(pool_puts(out, " ("));
  RDSI_RET_ON_ERR(pool_puts(out, size_buf));
  RDSI_RET_ON_ERR(pool_puts(out, ")\n"));

  rdsi_return_t fresh = rdsi_index_freshness(index);
  if (fresh != RDSI_SUCCESS) { // this isn't a hard stop error, it just changes str_lite_rdsi behavior
    RDSI_RET_ON_ERR(pool_puts(out, stale_idx_msg(fresh)));
    *is_fresh_out = false;
    return RDSI_SUCCESS;
  }
  *is_fresh_out = true;
  return RDSI_SUCCESS;
}

rdsi_return_t rdsi_resolve_elt_path(const rdsi_index_t *index, uint32_t elt_idx,
                                    rdsi_string_pool_t *out) {
  if (!index || !out || elt_idx >= index->elt_table.extent.n_used)
    return RDSI_FORMAT_ERR;

  uint32_t *chain = NULL;
  rdsi_table_extent_t chain_ext = {0, 0};
  rdsi_return_t err = RDSI_SUCCESS;

  uint32_t cur = elt_idx;
  while (rdsi_valid_idx_0base(cur, index->elt_table.extent.n_used) &&
         chain_ext.n_used < index->elt_table.extent.n_used) {
    RDSI_TABLE_PUSH(chain, chain_ext, cur, 64, err);
    RDSI_FREE_RET_ON_ERR(chain, err);
    cur = index->elt_table.elt_table[cur].parent_idx;
  }

  if (chain_ext.n_used <= 1) {
    free(chain);
    return pool_puts(out, "/");
  }

  for (uint32_t k = chain_ext.n_used - 1; k > 0; k--) {
    RDSI_FREE_RET_ON_ERR(chain, pool_elt_label(index, chain[k - 1], true, out));
  }
  free(chain);
  return RDSI_SUCCESS;
}

static rdsi_return_t print_resolved_rdsipath(const rdsi_index_t *index,
                                             uint32_t elt_idx,
                                             rdsi_string_pool_t *out) {
  RDSI_RET_ON_ERR(rdsi_resolve_elt_path(index, elt_idx, out));
  return pool_puts(out, "\n");
}

rdsi_return_t str_lite_index(rdsi_index_t *index, uint32_t elt_idx,
                             uint32_t max_depth, uint32_t max_kids,
                             rdsi_string_pool_t *out) {
  if (!index || !out || elt_idx >= index->elt_table.extent.n_used)
    return RDSI_FORMAT_ERR;

  bool is_fresh = false;
  RDSI_RET_ON_ERR(str_lite_print_header(index, out, &is_fresh));
  if (!is_fresh)
    return RDSI_SUCCESS;

  return str_lite_inner(index, elt_idx, max_depth, 0, max_kids, out);
}

rdsi_return_t str_lite_rdsipath(rdsi_index_t *index, const char *rdsipath,
                                uint32_t max_depth, uint32_t max_kids,
                                rdsi_string_pool_t *out) {
  if (!index || !out)
    return RDSI_FORMAT_ERR;
  rdsi_matchset_t matches = {0};
  RDSI_FREE_RET_ON_ERR(matches.elt_idxs, rdsi_resolve_start_elts(index, rdsipath, &matches));
  bool is_fresh = false;
  RDSI_FREE_RET_ON_ERR(matches.elt_idxs, str_lite_print_header(index, out, &is_fresh));
  if (!is_fresh) {
    free(matches.elt_idxs);
    return RDSI_SUCCESS;
  }
  if (matches.elts.n_used == 0) {
    RDSI_FREE_RET_ON_ERR(matches.elt_idxs, pool_puts(out, "[No matches for RDSI-Path '"));
    RDSI_FREE_RET_ON_ERR(matches.elt_idxs, pool_puts(out, rdsipath));
    RDSI_FREE_RET_ON_ERR(matches.elt_idxs, pool_puts(out, "']\n"));
  } else {
    for (uint32_t i = 0; i < matches.elts.n_used; i++) {
      if (rdsipath) {
        RDSI_FREE_RET_ON_ERR(matches.elt_idxs, pool_puts(out, "----------------------------------------\n"));
        RDSI_FREE_RET_ON_ERR(matches.elt_idxs, print_resolved_rdsipath(index, matches.elt_idxs[i], out));
      }
      RDSI_FREE_RET_ON_ERR(matches.elt_idxs, str_lite_inner(index, matches.elt_idxs[i], max_depth, 0, max_kids, out));
    }
  }
  free(matches.elt_idxs);
  return RDSI_SUCCESS;
}
