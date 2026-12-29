// C-only framework for extracting subobject that appears
// in the element table of the index. location of index
// to extract is handled via rdsipath (rdsipath.c).
//
// R interface for use with .Call  are in R_indexrds.c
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

// points a compressed stream at the index's (already populated) seek table
// for extraction. no-op for raw streams.
void rdsi_set_seek_table(rdsi_index_t *index, rdsi_input_t *stream) {
  if (!index || !stream)
    return;
  if (stream->mode == zran) {
    zran_stream_t *zstream = (zran_stream_t *)stream->stream;
    zstream->seek_table = &index->seek_table;
    zstream->indexing = false;
  } else if (STREAM_MODE_IS_BLOCK(stream->mode)) {
    rdsi_block_stream_t *bstream = (rdsi_block_stream_t *)stream->stream;
    bstream->seek_table = &index->seek_table;
    bstream->indexing = false;
  }
}

static rdsi_return_t init_extractor_header(rdsi_index_t *index,
                                           rdsi_input_t *stream,
                                           rdsi_extractor_t *extractor) {
  RDSI_RET_ON_ERR(rdsi_check_index_stream(index, stream));
  rdsi_set_seek_table(index, stream);
  stream->serial_mode = index->header.serial_mode;
  if (!extractor->plan) {
    extractor->plan =
        (rdsi_redirect_plan_t *)calloc(1, sizeof(rdsi_redirect_plan_t));
    if (!extractor->plan)
      return RDSI_MEM_ERR;
  }
  extractor->plan->blocks.n_used = 0;
  extractor->lit_pool.pool_nbytes = 0;

  offset lit_offset;
  RDSI_RET_ON_ERR(
      rdsi_pool_append(&extractor->lit_pool, index->header.raw_header,
                       index->header.raw_header_nbytes, &lit_offset));
  return append_redir_to_plan(
      extractor,
      (rdsi_redir_block_t){.redir_type = REDIR_LITERAL,
                           .offset = lit_offset,
                           .nbytes = index->header.raw_header_nbytes});
}

static void finish_extractor_init(rdsi_extractor_t *extractor,
                                     rdsi_input_t *stream) {
  extractor->cur_offset_in_block = 0;
  extractor->curblock_idx = 0;
  extractor->file_pos = UINT64_MAX; // always assume we need a seek the first time
  extractor->stream = stream;
}

// populates extractor->plan containing the redirect spans necessary
// to extract the single (sub)object elt_idx refers to
rdsi_return_t init_extractor(rdsi_index_t *index, rdsi_input_t *stream,
                             uint32_t elt_idx, rdsi_extractor_t *extractor) {
  if (!index || !stream || !extractor || elt_idx >= index->elt_table.extent.n_used)
    return RDSI_FORMAT_ERR;

  RDSI_RET_ON_ERR(init_extractor_header(index, stream, extractor));

  rdsi_elt_row_t *row = &index->elt_table.elt_table[elt_idx];
  offset target_start = row->start_voffset;
  offset target_end = (row->attrib_end_voffset != UINT64_MAX &&
                       row->attrib_end_voffset > row->body_end_voffset)
                          ? row->attrib_end_voffset
                          : row->body_end_voffset;

  // 1-based indexing for the extracted stream's ref table
  uint32_t next_remap_ref_idx = 1;
  uint32_t *idx_remapper =
      calloc(index->ref_table.extent.n_used + 1, sizeof(uint32_t));
  if (!idx_remapper)
    return RDSI_MEM_ERR;

  // this is recursive so we just need the one call
  rdsi_return_t failure =
      plan_refs_in_range(index, extractor, target_start, target_end,
                         idx_remapper, &next_remap_ref_idx);
  free(idx_remapper);
  RDSI_RET_ON_ERR(failure);

  finish_extractor_init(extractor, stream);
  return RDSI_SUCCESS;
}

static rdsi_return_t append_redir_to_plan(rdsi_extractor_t *extractor,
                                          rdsi_redir_block_t block) {
  if (block.nbytes == 0)
    return RDSI_SUCCESS; // nothing to add but not an error
  rdsi_return_t failure;
  RDSI_TABLE_PUSH(extractor->plan->redir_blocks, extractor->plan->blocks,
                  block, 512, failure);
  RDSI_RET_ON_ERR(failure);
  return RDSI_SUCCESS;
}

static uint32_t find_ref_event_idx(rdsi_index_t *index, offset target_start,
                                   offset target_end) {
  // binary search would be faster and is justified if this is ever slow in
  // practice
  rdsi_ref_event_t curevent = {0};
  for (uint32_t i = 0; i < index->ref_event_table.extent.n_used; i++) {
    curevent = index->ref_event_table.events[i];
    if (target_start <= curevent.voffset && target_end > curevent.voffset)
      return i;
    else if (target_end <= curevent.voffset)
      break;
  }
  return RDSI_NO_IDX;
}

static inline void encode_u32(uint32_t val, serial_mode_t mode,
                              uint8_t out[4]) {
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
  RDSI_RET_ON_ERR(rdsi_pool_append(lit_pool, buf, nbytes, &lit_off));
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
  offset curpos = range_start;

  // go through any events we have in the range.
  // if ev_idx == RDSI_NO_IDX this loop executes 0 times
  for (uint32_t i = ev_idx;
       i < index->ref_event_table.extent.n_used &&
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
      RDSI_RET_ON_ERR(append_redir_to_plan(
          extractor,
          (rdsi_redir_block_t){.redir_type = REDIR_FILE_BYTES,
                               .offset = curpos,
                               .nbytes = curevent.voffset - curpos}));
    }
    if (idx_remapper[curevent.ref_idx] !=
        0) { // ref used already in this stream, emit remapped literal
      rdsi_redir_block_t block_out;
      RDSI_RET_ON_ERR(
          ref_literal_to_block(&extractor->lit_pool, index->header.serial_mode,
                               &block_out, idx_remapper[curevent.ref_idx]));
      RDSI_RET_ON_ERR(append_redir_to_plan(extractor, block_out));
    } else {
      rdsi_ref_row_t refrow = index->ref_table.ref_table[curevent.ref_idx - 1];
      // get all the refs in *that* range
      // first use of this ref in this stream, emit file bytes + remapped
      // literal
      RDSI_RET_ON_ERR(plan_refs_in_range(index, extractor, refrow.ref_voffset,
                                         refrow.ref_end_voffset, idx_remapper,
                                         next_remap_ref_idx));
    }
    curpos = curevent.voffset + curevent.nbytes;
  }
  // consume the rest of the range after the last ref event we found
  if (curpos < range_end) {
    RDSI_RET_ON_ERR(append_redir_to_plan(
        extractor, (rdsi_redir_block_t){.redir_type = REDIR_FILE_BYTES,
                                        .offset = curpos,
                                        .nbytes = range_end - curpos}));
  }
  return RDSI_SUCCESS;
}

static rdsi_return_t emit_container_header(rdsi_extractor_t *extractor,
                                           serial_mode_t mode,
                                           uint32_t sxptype,
                                           uint64_t n_elts) {
  if (sxptype != VECSXP && sxptype != STRSXP)
    return RDSI_UNSUPPORTED_ERR;

  uint8_t hdr[16];
  uint32_t hdr_nbytes;
  encode_u32(sxptype, mode, hdr);
  if (n_elts <= (uint64_t)INT32_MAX) {
    encode_u32((uint32_t)n_elts, mode, hdr + 4);
    hdr_nbytes = 8;
  } else {
    encode_u32((uint32_t)-1, mode, hdr + 4);
    encode_u32((uint32_t)(n_elts >> 32), mode, hdr + 8);
    encode_u32((uint32_t)(n_elts & 0xFFFFFFFFu), mode, hdr + 12);
    hdr_nbytes = 16;
  }

  offset lit_off;
  RDSI_RET_ON_ERR(
      rdsi_pool_append(&extractor->lit_pool, hdr, hdr_nbytes, &lit_off));
  return append_redir_to_plan(
      extractor, (rdsi_redir_block_t){.redir_type = REDIR_LITERAL,
                                      .offset = lit_off,
                                      .nbytes = hdr_nbytes});
}

// populates extractor->plan to emit a single valid RDS containing a VECSXP
// list of all elements in elt_idxs[0..n_elts-1], sharing REFSXP remapping
// across elements in the output stream.
rdsi_return_t init_extractor_multi(rdsi_index_t *index, rdsi_input_t *stream,
                                   const uint32_t *elt_idxs, uint32_t n_elts,
                                   rdsi_extractor_t *extractor) {
  if (!index || !stream || !extractor || (n_elts > 0 && !elt_idxs))
    return RDSI_FORMAT_ERR;
  if (n_elts > (uint32_t)INT32_MAX)
    return RDSI_UNSUPPORTED_ERR;
  for (uint32_t i = 0; i < n_elts; i++) {
    if (elt_idxs[i] >= index->elt_table.extent.n_used)
      return RDSI_FORMAT_ERR;
  }

  RDSI_RET_ON_ERR(init_extractor_header(index, stream, extractor));
  RDSI_RET_ON_ERR(emit_container_header(extractor, index->header.serial_mode,
                                        VECSXP, (uint64_t)n_elts));

  if (n_elts > 0) {
    uint32_t next_remap_ref_idx = 1;
    uint32_t *idx_remapper =
        calloc(index->ref_table.extent.n_used + 1, sizeof(uint32_t));
    if (!idx_remapper)
      return RDSI_MEM_ERR;

    for (uint32_t i = 0; i < n_elts; i++) {
      rdsi_elt_row_t *row = &index->elt_table.elt_table[elt_idxs[i]];
      offset target_start = row->start_voffset;
      offset target_end = (row->attrib_end_voffset != UINT64_MAX &&
                           row->attrib_end_voffset > row->body_end_voffset)
                              ? row->attrib_end_voffset
                              : row->body_end_voffset;
      RDSI_FREE_RET_ON_ERR(
          idx_remapper,
          plan_refs_in_range(index, extractor, target_start, target_end,
                             idx_remapper, &next_remap_ref_idx));
    }
    free(idx_remapper);
  }

  finish_extractor_init(extractor, stream);
  return RDSI_SUCCESS;
}

rdsi_return_t handle_one_charsxp(rdsi_input_t *stream, rdsi_elt_row_t strsxp_row, offset *pos_in_str) {
  uint32_t packed;
  RDSI_RET_ON_ERR(read_u32(stream, &packed));
  if (RDS_SXPTYPE(packed) != CHARSXP) return RDSI_FORMAT_ERR;
  int32_t nchars;
  RDSI_RET_ON_ERR(read_i32(stream, &nchars));
  if (nchars < -1) return RDSI_FORMAT_ERR;
  else if (nchars > 0) RDSI_RET_ON_ERR(stream->skip(stream, (uint64_t)nchars));
  *pos_in_str = stream->position(stream) - strsxp_row.start_voffset;
  return RDSI_SUCCESS;
}

rdsi_return_t string_elt_seek(rdsi_index_t *index, rdsi_input_t *stream, uint32_t elt_idx,
                              offset str_pos, offset *out) {
  if (!out) return RDSI_FORMAT_ERR;
  rdsi_elt_row_t strrow = index->elt_table.elt_table[elt_idx];
  if (RDS_SXPTYPE(strrow.packed_flags) != STRSXP) return RDSI_INTERNAL_ERR;
  RDSI_RET_ON_ERR(stream->seek(stream, rdsi_vector_payload_start(strrow)));
  offset pos_in_char = 0;

  for (offset i = 0; i < str_pos; i++) {
    RDSI_RET_ON_ERR(handle_one_charsxp(stream, strrow, &pos_in_char));
  }
  *out = stream->position(stream);
  return RDSI_SUCCESS;
}

rdsi_return_t init_extractor_str_multi(rdsi_index_t *index, rdsi_input_t *stream, uint32_t elt_idx,
  offset str_pos, offset n_elts, rdsi_extractor_t *extractor) {
  if (!index || !stream || !extractor) return RDSI_FORMAT_ERR;
  if (elt_idx >= index->elt_table.extent.n_used) return RDSI_FORMAT_ERR;
  rdsi_elt_row_t strrow = index->elt_table.elt_table[elt_idx];
  if (strrow.length < 0 || str_pos > (offset)strrow.length ||
      n_elts > (offset)strrow.length - str_pos)
    return RDSI_FORMAT_ERR;

  RDSI_RET_ON_ERR(init_extractor_header(index, stream, extractor));
  RDSI_RET_ON_ERR(emit_container_header(extractor, index->header.serial_mode,
                                        STRSXP, n_elts));
  offset byte_start, byte_end;
  RDSI_RET_ON_ERR(string_elt_seek(index, stream, elt_idx, str_pos, &byte_start));
  for (offset i = 0; i < n_elts; i++) {
    RDSI_RET_ON_ERR(handle_one_charsxp(stream, index->elt_table.elt_table[elt_idx], &byte_end));
  }
  byte_end = stream->position(stream);
  RDSI_RET_ON_ERR(append_redir_to_plan(extractor, (rdsi_redir_block_t){.redir_type = REDIR_FILE_BYTES, .offset = byte_start, .nbytes = byte_end - byte_start}));
  finish_extractor_init(extractor, stream);
  return RDSI_SUCCESS;
}

rdsi_return_t rdsi_read_redir_stream(rdsi_extractor_t *extractor, uint8_t *out,
                                     size_t nbytes, size_t *n_read_out) {
  if (n_read_out)
    *n_read_out = 0;
  rdsi_redir_block_t curblock;
  size_t copied = 0;
  size_t avail_in_block;
  size_t to_copy = nbytes;
  size_t this_copy;
  offset want_file_pos;

  while (copied < nbytes) {
    if (extractor->curblock_idx >= extractor->plan->blocks.n_used) {
      if (n_read_out)
        *n_read_out = copied;
      return RDSI_READ_ERR;
    }
    curblock = extractor->plan->redir_blocks[extractor->curblock_idx];
    avail_in_block = curblock.nbytes - extractor->cur_offset_in_block;
    this_copy = (avail_in_block < to_copy) ? avail_in_block : to_copy;
    if (curblock.redir_type == REDIR_LITERAL) {
      memcpy(out + copied,
             extractor->lit_pool.pool + curblock.offset +
                 extractor->cur_offset_in_block,
             this_copy);
    } else {
      want_file_pos = curblock.offset + extractor->cur_offset_in_block;
      if (extractor->file_pos != want_file_pos) {
        RDSI_RET_ON_ERR(
            extractor->stream->seek(extractor->stream, want_file_pos));
        extractor->file_pos = want_file_pos;
      }
      RDSI_RET_ON_ERR(
          extractor->stream->read(extractor->stream, out + copied, this_copy));
      extractor->file_pos += this_copy;
    }
    copied += this_copy;
    to_copy -= this_copy;
    if (n_read_out)
      *n_read_out = copied;
    extractor->cur_offset_in_block += this_copy;
    if (extractor->cur_offset_in_block == curblock.nbytes) {
      extractor->cur_offset_in_block = 0;
      extractor->curblock_idx++;
    }
  }

  return RDSI_SUCCESS;
}

void free_extractor(rdsi_extractor_t *extractor) {
  if (!extractor)
    return;
  rdsi_pool_free(&extractor->lit_pool);
  if (extractor->plan)
    free(extractor->plan->redir_blocks); // safe even if its NULL
  free(extractor->plan);
  extractor->plan = NULL;
  // don't free extractor itself, caller owns it
}

static uint64_t total_plan_bytes(rdsi_extractor_t *extractor) {
  uint64_t total = 0;
  for (uint32_t i = 0; i < extractor->plan->blocks.n_used; i++) {
    total += extractor->plan->redir_blocks[i].nbytes;
  }
  return total;
}

// remember, extractor is already single subobject specific
// so we want everythning this extractor knows about
#define RDSI_WRITE_CHUNK_SIZE 1024

rdsi_return_t rdsi_write_subobj_fp(rdsi_extractor_t *extractor, FILE *fp) {
  if (!extractor || !extractor->plan || !fp)
    return RDSI_FORMAT_ERR;

  extractor->curblock_idx = 0;
  extractor->cur_offset_in_block = 0;

  uint64_t total_bytes = total_plan_bytes(extractor);
  uint64_t bytes_read = 0;
  uint64_t bytes_left = total_bytes;
  size_t this_read, actual_read;
  uint8_t buf[RDSI_WRITE_CHUNK_SIZE];

  while (bytes_read < total_bytes) {
    this_read = (bytes_left > RDSI_WRITE_CHUNK_SIZE) ? RDSI_WRITE_CHUNK_SIZE
                                                     : (size_t)bytes_left;
    RDSI_RET_ON_ERR(
        rdsi_read_redir_stream(extractor, buf, this_read, &actual_read));
    if (actual_read != this_read)
      return RDSI_READ_ERR;
    bytes_read += actual_read;
    bytes_left -= actual_read;
    if (fwrite(buf, 1, actual_read, fp) != actual_read)
      return RDSI_WRITE_ERR;
  }
  return RDSI_SUCCESS;
}

rdsi_return_t rdsi_write_subobj_file(rdsi_extractor_t *extractor,
                                     const char *fname) {
  if (!extractor || !extractor->plan || !fname)
    return RDSI_FORMAT_ERR;

  FILE *fp = fopen(fname, "wb");
  if (!fp)
    return RDSI_WRITE_ERR;

  rdsi_return_t failure = rdsi_write_subobj_fp(extractor, fp);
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

// this just dumps the bytes into buff if there's enough declared room.
// caller's job to cast to the correct type.
// there are no redirects within atomic vector payloads, so
// we don't even need an extractor for this, just voffset arithmetic
rdsi_return_t rdsi_extract_atomic_data(rdsi_index_t *index,
                                       rdsi_input_t *stream, offset elt_idx,
                                       offset idx_in_data,
                                       offset vec_elts_to_read, void *buff,
                                       offset *nbytes_buff) {
  if (!index || !stream || !buff || !nbytes_buff)
    return RDSI_UNSUPPORTED_ERR;
  if (elt_idx >= index->elt_table.extent.n_used || vec_elts_to_read == 0)
    return RDSI_READ_ERR;
  rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
  RDSI_RET_ON_ERR(rdsi_check_index_stream(index, stream));
  rdsi_set_seek_table(index, stream);
  stream->serial_mode = index->header.serial_mode;

  uint32_t sxptype = RDS_SXPTYPE(elt_row.packed_flags);
  uint32_t eltsize = rdsi_atomic_elt_size(sxptype);
  if (eltsize == UINT32_MAX || !RDSI_ATOMIC_EXTRACTABLE(sxptype))
    return RDSI_UNSUPPORTED_ERR;
  if (elt_row.length <= 0 || idx_in_data >= (offset)elt_row.length ||
      vec_elts_to_read > (offset)elt_row.length - idx_in_data)
    return RDSI_READ_ERR;

  if (vec_elts_to_read > UINT64_MAX / eltsize ||
      idx_in_data > UINT64_MAX / eltsize)
    return RDSI_READ_ERR;
  offset nbytes = (offset)eltsize * vec_elts_to_read;
  offset byte_offset = (offset)eltsize * idx_in_data;
  offset data_start = rdsi_vector_payload_start(elt_row);
  if (data_start < elt_row.start_voffset ||
      data_start > elt_row.body_end_voffset ||
      byte_offset > elt_row.body_end_voffset - data_start)
    return RDSI_READ_ERR;
  offset read_start = data_start + byte_offset;
  if (nbytes > elt_row.body_end_voffset - read_start)
    return RDSI_READ_ERR;
  if (nbytes > *nbytes_buff)
    return RDSI_READ_ERR;
  RDSI_RET_ON_ERR(stream->seek(stream, read_start));
  RDSI_RET_ON_ERR(stream->read(stream, buff, nbytes));
  // eltsize 1 (raw) doesn't require any decoding
  if (eltsize == 4)  // int, lgl
    decode_int32_block(buff, vec_elts_to_read, index->header.serial_mode);
  else if (eltsize == 8) // real
    decode_int64_block(buff, vec_elts_to_read, index->header.serial_mode);
  else if (eltsize == 16) // complex
    decode_int64_block(buff, 2*vec_elts_to_read, index->header.serial_mode);
  *nbytes_buff = nbytes;
  return RDSI_SUCCESS;
}

offset rdsi_vector_payload_start(rdsi_elt_row_t elt_row) {
  return elt_row.start_voffset + ((elt_row.length > INT32_MAX) ? 16u : 8u);
}

// VECSXP and STRSXP: initializes caller-owned extractor with a valid RDS
// stream containing the contiguous slice [idx_in_data, idx_in_data + vec_elts_to_read - 1].
rdsi_return_t rdsi_extract_list_data(rdsi_index_t *index, rdsi_input_t *stream,
                                     uint32_t elt_idx, offset idx_in_data,
                                     offset vec_elts_to_read,
                                     rdsi_extractor_t *extractor) {
  if (!index || !stream || !extractor)
    return RDSI_FORMAT_ERR;
  if (elt_idx >= index->elt_table.extent.n_used)
    return RDSI_FORMAT_ERR;

  rdsi_elt_row_t row = index->elt_table.elt_table[elt_idx];
  switch (RDS_SXPTYPE(row.packed_flags)) {
    case VECSXP: {
      if (vec_elts_to_read > (offset)row.n_kids ||
          idx_in_data > (offset)row.n_kids - vec_elts_to_read)
        return RDSI_FORMAT_ERR;
      if (vec_elts_to_read > (offset)INT32_MAX)
        return RDSI_UNSUPPORTED_ERR;
      if (vec_elts_to_read == 0)
        return init_extractor_multi(index, stream, NULL, 0, extractor);
      if (row.first_elt_idx == RDSI_NO_IDX)
        return RDSI_FORMAT_ERR;
      uint32_t *idx_array = calloc((size_t)vec_elts_to_read, sizeof(uint32_t));
      if (!idx_array)
        return RDSI_MEM_ERR;
      for (uint32_t i = 0; i < (uint32_t)vec_elts_to_read; i++) {
        idx_array[i] = row.first_elt_idx + (uint32_t)idx_in_data + i;
      }
      rdsi_return_t rc = init_extractor_multi(index, stream, idx_array,
                                              (uint32_t)vec_elts_to_read,
                                              extractor);
      free(idx_array);
      return rc;
    }
    case STRSXP:
      return init_extractor_str_multi(index, stream, elt_idx, idx_in_data,
                                      vec_elts_to_read, extractor);
    default:
      return RDSI_UNSUPPORTED_ERR;
  }
}

uint32_t rdsi_atomic_elt_size(int sexptype) {
  switch (sexptype) {
    case INTSXP: return sizeof(int);
    case LGLSXP: return sizeof(int);
    case REALSXP: return sizeof(double);
    case CPLXSXP: return 2*sizeof(double); // Rcomplex
    case RAWSXP: return sizeof(char);
    default: return UINT32_MAX;
  }
  return UINT32_MAX; // never reached
}
