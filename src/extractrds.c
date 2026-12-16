// This is the C only framework for preparing a remapped
// stream for passing to R_unserialize and for bare value
// extraction of atomic values without hitting the R API.
// This file will include R headers (via indexrds.h)
// for, e.g., the SEXPTYPE enum, but will not need to
// link against R.
//
// The actual R interfacing code will live in r_extractrds.c.
#include "indexrds.h"

static rdsi_return_t append_redir_to_plan(rdsi_extractor_t *extractor,
                                          rdsi_redir_block_t block);
static uint32_t find_ref_event_idx(rdsi_index_t *index, offset target_start,
                                   offset target_end);
static rdsi_return_t ref_literal_to_block(rdsi_string_pool_t *lit_pool,
                                          serial_mode_t mode,
                                          rdsi_redir_block_t *block_out,
                                          uint32_t idx_out);
static rdsi_return_t plan_refs_in_range(rdsi_index_t *index,
                                        rdsi_extractor_t *extractor,
                                        offset range_start, offset range_end,
                                        uint32_t *idx_remapper,
                                        uint32_t *next_remap_ref_idx);

// populates extractor->plan containing the redirect spans necessary
// to extract the single (sub)object elt_idx refers to
rdsi_return_t init_extractor(rdsi_index_t *index, rdsi_input_t *stream,
                             uint32_t elt_idx, rdsi_extractor_t *extractor) {
  if (!index || !stream || !extractor || elt_idx >= index->elt_table.n_elts)
    return RDSI_FORMAT_ERR;

  rdsi_return_t failure = rdsi_check_freshness(index);
  if (failure != RDSI_SUCCESS)
    return failure;
  if (!extractor->plan) {
    extractor->plan =
        (rdsi_redirect_plan_t *)calloc(1, sizeof(rdsi_redirect_plan_t));
    if (!extractor->plan)
      return RDSI_MEM_ERR;
    extractor->plan->redir_blocks = calloc(2, sizeof(rdsi_redir_block_t));
    if (!extractor->plan->redir_blocks) {
      free(extractor->plan);
      extractor->plan = NULL;
      return RDSI_MEM_ERR;
    }
    extractor->plan->max_blocks = 2;
  }
  extractor->plan->n_blocks = 0;
  extractor->lit_pool.pool_nbytes = 0;

  offset lit_offset;
  failure = rdsi_pool_append(&extractor->lit_pool, index->header.raw_header,
                             index->header.raw_header_nbytes, &lit_offset);
  if (failure)
    return failure;
  failure = append_redir_to_plan(
      extractor,
      (rdsi_redir_block_t){.redir_type = REDIR_LITERAL,
                           .offset = lit_offset,
                           .nbytes = index->header.raw_header_nbytes});
  if (failure)
    return failure;

  rdsi_elt_row_t *row = &index->elt_table.elt_table[elt_idx];
  offset target_start = row->payload_start_voffset;
  offset target_end = (row->attrib_end_voffset != UINT64_MAX &&
                       row->attrib_end_voffset > row->payload_end_voffset)
                          ? row->attrib_end_voffset
                          : row->payload_end_voffset;

  // 1-based indexing for the extracted stream's ref table
  uint32_t next_remap_ref_idx = 1;
  uint32_t *idx_remapper =
      calloc(index->ref_table.n_refs + 1, sizeof(uint32_t));
  if (!idx_remapper)
    return RDSI_MEM_ERR;

  // this is recursive so we just need the one call
  failure = plan_refs_in_range(index, extractor, target_start, target_end,
                               idx_remapper, &next_remap_ref_idx);
  free(idx_remapper);
  if (failure)
    return failure;

  extractor->cur_offset_in_block = 0;
  extractor->curblock_idx = 0;
  extractor->file_pos =
      UINT64_MAX; // always assume we need a seek the first time
  extractor->stream = stream;
  return RDSI_SUCCESS;
}

static rdsi_return_t append_redir_to_plan(rdsi_extractor_t *extractor,
                                          rdsi_redir_block_t block) {
  if (block.nbytes == 0)
    return RDSI_SUCCESS; // nothing to add but not an error
  rdsi_return_t failure;
  RDSI_MAYBE_GROW(extractor->plan->redir_blocks, extractor->plan->n_blocks,
                  extractor->plan->max_blocks, 1, 512, failure);
  if (failure)
    return failure;
  extractor->plan->redir_blocks[extractor->plan->n_blocks] = block;
  extractor->plan->n_blocks++;
  return RDSI_SUCCESS;
}

static uint32_t find_ref_event_idx(rdsi_index_t *index, offset target_start,
                                   offset target_end) {
  // binary search would be faster and is justified if this is ever slow in
  // practice
  rdsi_ref_event_t curevent = {0};
  for (uint32_t i = 0; i < index->ref_event_table.n_events; i++) {
    curevent = index->ref_event_table.events[i];
    if (target_start <= curevent.voffset && target_end > curevent.voffset)
      return i;
    else if (target_end <= curevent.voffset)
      break;
  }
  return RDSI_NO_IDX;
}

static inline void encode_u32(uint32_t val, serial_mode_t mode, uint8_t out[4]) {
  if (mode == 'X') {
    out[0] = (uint8_t)((val >> 24) & 0xFFu);
    out[1] = (uint8_t)((val >> 16) & 0xFFu);
    out[2] = (uint8_t)((val >> 8) & 0xFFu);
    out[3] = (uint8_t)(val & 0xFFu);
  } else {
    memcpy(out, &val, 4);
  }
}

static rdsi_return_t
ref_literal_to_block(rdsi_string_pool_t *lit_pool, serial_mode_t mode,
                     rdsi_redir_block_t *block_out,
                     uint32_t idx_out) { // ***AFTER REMAP***
  uint8_t buf[8];
  uint8_t nbytes = (idx_out <= RDS_REF_4B_CUTOFF) ? 4 : 8;
  uint32_t word0 =
      (nbytes == 4)
          ? ((idx_out << 8) |
             (uint32_t)
                 REFSXP) // 24 bits for small value and 8 bits for REFSXP type
          : (uint32_t)REFSXP; // 0 bits from new_ref_idx go into word0 here
  encode_u32(word0, mode, buf);
  if (nbytes == 8) {
    // all 32 bits of idx goes to second word in this case
    encode_u32(idx_out, mode, buf + 4);
  }
  offset lit_off;
  rdsi_return_t failure = rdsi_pool_append(lit_pool, buf, nbytes, &lit_off);
  if (failure)
    return failure;
  *block_out = (rdsi_redir_block_t){
      .redir_type = REDIR_LITERAL, .offset = lit_off, .nbytes = nbytes};
  return RDSI_SUCCESS;
}

static rdsi_return_t plan_refs_in_range(rdsi_index_t *index,
                                        rdsi_extractor_t *extractor,
                                        offset range_start, offset range_end,
                                        uint32_t *idx_remapper,
                                        uint32_t *next_remap_ref_idx) {
  uint32_t ev_idx = find_ref_event_idx(index, range_start, range_end);
  rdsi_return_t failure;
  offset curpos = range_start;

  // go through any events we have in the range.
  // if ev_idx == RDSI_NO_IDX this loop executes 0 times
  for (uint32_t i = ev_idx;
       i < index->ref_event_table.n_events &&
       index->ref_event_table.events[i].voffset < range_end;
       i++) {
    rdsi_ref_event_t curevent = index->ref_event_table.events[i];
    if (curevent.is_def) {
      // definition bytes stay in the file stream
      idx_remapper[curevent.ref_idx] = *next_remap_ref_idx;
      *next_remap_ref_idx += 1;
      continue;
    }
    // consume file bytes up to the event if needed
    if (curpos < curevent.voffset) {
      failure = append_redir_to_plan(
          extractor, (rdsi_redir_block_t){.redir_type = REDIR_FILE_BYTES,
                                          .offset = curpos,
                                          .nbytes = curevent.voffset - curpos});
      if (failure)
        return failure;
    }
    if (idx_remapper[curevent.ref_idx] !=
        0) { // ref used already in this stream, emit remapped literal
      rdsi_redir_block_t block_out;
      failure =
          ref_literal_to_block(&extractor->lit_pool, index->header.serial_mode,
                               &block_out, idx_remapper[curevent.ref_idx]);
      if (failure)
        return failure;
      failure = append_redir_to_plan(extractor, block_out);
      if (failure)
        return failure;
    } else {
      rdsi_ref_row_t refrow = index->ref_table.ref_table[curevent.ref_idx - 1];
      // get all the refs in *that* range
      failure = plan_refs_in_range(index, extractor, refrow.ref_voffset,
                                   refrow.ref_end_voffset, idx_remapper,
                                   next_remap_ref_idx);
      // first use of this ref in this stream, emit file bytes + remapped
      // literal
      if (failure)
        return failure;
    }
    curpos = curevent.voffset + curevent.nbytes;
  }
  // consume the rest of the range after the last ref event we found
  if (curpos < range_end) {
    failure = append_redir_to_plan(
        extractor, (rdsi_redir_block_t){.redir_type = REDIR_FILE_BYTES,
                                        .offset = curpos,
                                        .nbytes = range_end - curpos});
    if (failure)
      return failure;
  }
  return RDSI_SUCCESS;
}

rdsi_return_t rdsi_read_redir_stream(rdsi_extractor_t *extractor, uint8_t *out,
                                     size_t nbytes, size_t *n_read_out) {
  if (n_read_out) *n_read_out = 0;
  rdsi_redir_block_t curblock;
  size_t copied = 0;
  size_t avail_in_block;
  size_t to_copy = nbytes;
  size_t this_copy;
  offset want_file_pos;
  int fail;
  uint64_t nread;

  while (copied < nbytes) {
    if (extractor->curblock_idx >= extractor->plan->n_blocks) {
        if (n_read_out) *n_read_out = copied;
        return RDSI_READ_ERR;
    }
    curblock = extractor->plan->redir_blocks[extractor->curblock_idx];
    avail_in_block = curblock.nbytes - extractor->cur_offset_in_block;
    this_copy = (avail_in_block < to_copy) ? avail_in_block : to_copy;
    if (curblock.redir_type == REDIR_LITERAL) {
        memcpy(out + copied, extractor->lit_pool.pool + curblock.offset + extractor->cur_offset_in_block, this_copy);
    } else {
        want_file_pos = curblock.offset + extractor->cur_offset_in_block;
        if (extractor->file_pos != want_file_pos) {
            fail = extractor->stream->seek(extractor->stream, want_file_pos);
            if(fail) return RDSI_READ_ERR;
            extractor->file_pos = want_file_pos;
        }
        nread = extractor->stream->read(extractor->stream, out + copied, this_copy);
        if (nread == UINT64_MAX) return RDSI_READ_ERR;
        extractor->file_pos += nread;
    }
    copied += this_copy;
    to_copy -= this_copy;
    if (n_read_out) *n_read_out = copied;
    extractor->cur_offset_in_block += this_copy;
    if (extractor->cur_offset_in_block == curblock.nbytes) {
        extractor->cur_offset_in_block = 0;
        extractor->curblock_idx++;
    }
  }
  
  return RDSI_SUCCESS;
}

void free_extractor(rdsi_extractor_t *extractor) {
    if (!extractor) return;
    rdsi_pool_free(&extractor->lit_pool);
    if (extractor->plan) free(extractor->plan->redir_blocks); // safe even if its NULL
    free(extractor->plan);
    extractor->plan = NULL;
    // don't free extractor itself, caller owns it
}

static uint64_t total_plan_bytes(rdsi_extractor_t *extractor) {
    uint64_t total = 0;
    for (uint32_t i = 0; i < extractor->plan->n_blocks; i++) {
        total += extractor->plan->redir_blocks[i].nbytes;
    }
    return total;
}

// remember, extractor is already single subobject specific
// so we want everythning this extractor knows about
#define RDSI_WRITE_CHUNK_SIZE 1024

rdsi_return_t rdsi_write_subobj_file(rdsi_extractor_t *extractor, const char *fname) {
    if (!extractor || !extractor->plan || !fname) return RDSI_FORMAT_ERR;

    extractor->curblock_idx = 0;
    extractor->cur_offset_in_block = 0;

    uint64_t total_bytes = total_plan_bytes(extractor);
    uint64_t bytes_read = 0;
    uint64_t bytes_left = total_bytes;
    size_t this_read, actual_read;
    uint8_t buf[RDSI_WRITE_CHUNK_SIZE];
    rdsi_return_t failure = RDSI_SUCCESS;

    FILE *fp = fopen(fname, "wb");
    if (!fp) return RDSI_WRITE_ERR;

    while (bytes_read < total_bytes) {
        this_read = (bytes_left > RDSI_WRITE_CHUNK_SIZE) ? RDSI_WRITE_CHUNK_SIZE : (size_t)bytes_left;
        failure = rdsi_read_redir_stream(extractor, buf, this_read, &actual_read);
        if (failure) break;
        if (actual_read != this_read) {
            failure = RDSI_READ_ERR;
            break;
        }
        bytes_read += actual_read;
        bytes_left -= actual_read;
        if (fwrite(buf, 1, actual_read, fp) != actual_read) {
            failure = RDSI_WRITE_ERR;
            break;
        }
    }
    if (fclose(fp) != 0 && failure == RDSI_SUCCESS) {
        failure = RDSI_WRITE_ERR;
    }
    return failure;
}

static void format_bytes(uint64_t nbytes, char *buf, size_t buf_len) {
    if (nbytes < 1024u) {
        snprintf(buf, buf_len, "%llu B", (unsigned long long)nbytes);
    } else if (nbytes < 1024u * 1024u) {
        snprintf(buf, buf_len, "%.1f KB", (double)nbytes / 1024.0);
    } else if (nbytes < 1024ULL * 1024ULL * 1024ULL) {
        snprintf(buf, buf_len, "%.1f MB", (double)nbytes / (1024.0 * 1024.0));
    } else {
        snprintf(buf, buf_len, "%.2f GB", (double)nbytes / (1024.0 * 1024.0 * 1024.0));
    }
}

static void print_depth_guides(FILE *out, uint32_t depth) {
    if (depth > 0) {
        fprintf(out, " ");
        for (uint32_t d = 1; d < depth; d++) {
            fprintf(out, ".. ");
        }
    }
}

static void str_lite_inner(rdsi_index_t *index, uint32_t elt_idx, uint32_t max_depth,
                               uint32_t depth, uint32_t max_kids, FILE *out) {
    if (depth > max_depth) return;
    if (!index || !out || elt_idx >= index->elt_table.n_elts) return;

    rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
    uint32_t sxp = RDS_SXPTYPE(elt_row.packed_flags);
    const char *sxp_str = rds_type_to_sxpstr(sxp);
    bool is_vec_type = (sxp == LGLSXP || sxp == INTSXP || sxp == REALSXP ||
                        sxp == CPLXSXP || sxp == STRSXP || sxp == RAWSXP ||
                        sxp == VECSXP || sxp == EXPRSXP || sxp == CHARSXP ||
                        sxp == SYMSXP);

    print_depth_guides(out, depth);

    if (elt_row.attr_tag_ref_idx != RDSI_NO_IDX &&
        elt_row.attr_tag_ref_idx >= 1 &&
        elt_row.attr_tag_ref_idx <= index->ref_table.n_refs) {
        rdsi_ref_row_t tag_ref = index->ref_table.ref_table[elt_row.attr_tag_ref_idx - 1];
        if (tag_ref.str_pool_offset != UINT64_MAX && tag_ref.str_nbytes > 0) {
            fprintf(out, "- @%.*s", (int)tag_ref.str_nbytes,
                    (const char *)(index->string_pool.pool + tag_ref.str_pool_offset));
        } else {
            fprintf(out, "- @<unnamed>");
        }
    } else if (elt_row.parent_idx != RDSI_NO_IDX) {
        rdsi_elt_row_t parent_row = index->elt_table.elt_table[elt_row.parent_idx];
        uint32_t first_name_idx = parent_row.first_names_idx;
        if (first_name_idx != RDSI_NO_IDX && parent_row.first_elt_idx != RDSI_NO_IDX) {
            uint32_t name_idx = first_name_idx + (elt_idx - parent_row.first_elt_idx);
            rdsi_name_row_t name_row = index->name_table.name_table[name_idx];
            if (name_row.str_offset != UINT64_MAX && name_row.str_nbytes > 0) {
                fprintf(out, "$ %.*s", (int)name_row.str_nbytes,
                        (const char *)(index->string_pool.pool + name_row.str_offset));
            } else {
                fprintf(out, "$ [%u]", (elt_idx - parent_row.first_elt_idx) + 1);
            }
        } else if (parent_row.first_elt_idx != RDSI_NO_IDX) {
            fprintf(out, "$ [%u]", (elt_idx - parent_row.first_elt_idx) + 1);
        } else {
            fprintf(out, "$ -");
        }
    } else {
        fprintf(out, "ROOT");
    }

    char size_buf[32];
    format_bytes(elt_row.payload_end_voffset - elt_row.payload_start_voffset,
                 size_buf, sizeof(size_buf));

    fprintf(out, " [%s", sxp_str ? sxp_str : "UNKNOWN");
    if (RDS_ISS4(elt_row.packed_flags)) {
        fprintf(out, ", S4");
    } else if (RDS_ISOBJ(elt_row.packed_flags)) {
        fprintf(out, ", S3");
    }
    if (is_vec_type || elt_row.length > 0) {
        fprintf(out, ", len=%lld", (long long)elt_row.length);
    }
    if (elt_row.n_kids > 0) {
        fprintf(out, ", kids=%u", elt_row.n_kids);
    }
    if (elt_row.n_attrib > 0) {
        fprintf(out, ", attrs=%u", elt_row.n_attrib);
    }
    fprintf(out, "] (%s)\n", size_buf);

    if (depth == max_depth) {
        if (elt_row.n_kids > 0 || elt_row.n_attrib > 0) {
            print_depth_guides(out, depth + 1);
            fprintf(out, "<truncated>\n");
        }
        return;
    }

    if (elt_row.n_kids > 0 && elt_row.first_elt_idx != RDSI_NO_IDX) {
        if (max_kids > 0 && elt_row.n_kids > max_kids) {
            uint32_t head_n = (max_kids + 1) / 2;
            uint32_t tail_n = max_kids - head_n;
            for (uint32_t i = 0; i < head_n; i++) {
                str_lite_inner(index, elt_row.first_elt_idx + i, max_depth, depth + 1, max_kids, out);
            }
            print_depth_guides(out, depth + 1);
            fprintf(out, "<... %u more children ...>\n", elt_row.n_kids - max_kids);
            for (uint32_t i = elt_row.n_kids - tail_n; i < elt_row.n_kids; i++) {
                str_lite_inner(index, elt_row.first_elt_idx + i, max_depth, depth + 1, max_kids, out);
            }
        } else {
            for (uint32_t i = 0; i < elt_row.n_kids; i++) {
                str_lite_inner(index, elt_row.first_elt_idx + i, max_depth, depth + 1, max_kids, out);
            }
        }
    }
    if (elt_row.n_attrib > 0 && elt_row.first_attr_elt_idx != RDSI_NO_IDX) {
        for (uint32_t j = 0; j < elt_row.n_attrib; j++) {
            str_lite_inner(index, elt_row.first_attr_elt_idx + j, max_depth, depth + 1, max_kids, out);
        }
    }
}

void str_lite_index(rdsi_index_t *index, uint32_t elt_idx, uint32_t max_depth,
                    uint32_t max_kids, FILE *out) {
    if (!index || !out || elt_idx >= index->elt_table.n_elts) return;

    char size_buf[32];
    format_bytes(index->header.target_size, size_buf, sizeof(size_buf));
    fprintf(out, "RDSI for %s (%s)\n",
            index->filename ? index->filename : "<unknown>", size_buf);

    rdsi_return_t fresh = rdsi_check_freshness(index);
    if (fresh != RDSI_SUCCESS) {
        switch (fresh) {
            case RDSI_STALE_SIZE:
                fprintf(out, "[STALE INDEX (file size mismatch) - contents omitted]\n");
                break;
            case RDSI_STALE_MTIME:
                fprintf(out, "[STALE INDEX (file mtime mismatch) - contents omitted]\n");
                break;
            case RDSI_READ_ERR:
                fprintf(out, "[STALE INDEX (target file unreadable or missing) - contents omitted]\n");
                break;
            default:
                fprintf(out, "[STALE INDEX - contents omitted]\n");
                break;
        }
        return;
    }

    str_lite_inner(index, elt_idx, max_depth, 0, max_kids, out);
}