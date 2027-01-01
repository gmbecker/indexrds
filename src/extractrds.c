// C-only framework for extracting subobject that appears
// in the element table of the index. location of index
// to extract is handled via rdsipath (rdsipath.c).
//
// R interface for use with .Call  are in R_indexrds.c
#include "indexrds.h"

/* =========================================================================
 * 1. Redirection Stream Machinery
 * ========================================================================= */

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

#define RDSI_PREFETCH_MAX_NBYTES (16u * 1024u * 1024u) // tunable
#define RDSI_REF_CACHE_MAX_ENTRY_NBYTES 4096u
#define RDSI_REF_CACHE_MAX_TOTAL_NBYTES (2u * 1024u * 1024u)

static bool ref_cache_lookup(const rdsi_index_t *index, uint32_t ref_idx,
                             const uint8_t **bytes_out, uint32_t *nbytes_out) {
  if (ref_idx == 0 || ref_idx > index->ref_cache.n_slots)
    return false;
  offset off = index->ref_cache.offsets[ref_idx - 1];
  if (off == UINT64_MAX)
    return false;
  *bytes_out = index->ref_cache.pool.pool + off;
  *nbytes_out = index->ref_cache.nbytes[ref_idx - 1];
  return true;
}

static void ref_cache_store(rdsi_index_t *index, uint32_t ref_idx,
                            const uint8_t *bytes, offset nbytes) {
  uint32_t n_refs = index->ref_table.extent.n_used;
  if (ref_idx == 0 || ref_idx > n_refs || nbytes == 0 ||
      nbytes > RDSI_REF_CACHE_MAX_ENTRY_NBYTES)
    return;
  if ((offset)index->ref_cache.pool.pool_nbytes >
      RDSI_REF_CACHE_MAX_TOTAL_NBYTES - nbytes)
    return;

  if (index->ref_cache.n_slots == 0) {
    offset *offs = (offset *)malloc((size_t)n_refs * sizeof(*offs));
    uint32_t *lens = (uint32_t *)calloc((size_t)n_refs, sizeof(*lens));
    if (!offs || !lens) {
      free(offs);
      free(lens);
      return;
    }
    for (uint32_t i = 0; i < n_refs; i++) {
      offs[i] = UINT64_MAX;
    }
    index->ref_cache.offsets = offs;
    index->ref_cache.nbytes = lens;
    index->ref_cache.n_slots = n_refs;
  }

  if (index->ref_cache.offsets[ref_idx - 1] != UINT64_MAX)
    return;

  offset pool_off = UINT64_MAX;
  if (rdsi_pool_append(&index->ref_cache.pool, bytes, (int64_t)nbytes,
                       &pool_off) != RDSI_SUCCESS)
    return;
  index->ref_cache.offsets[ref_idx - 1] = pool_off;
  index->ref_cache.nbytes[ref_idx - 1] = (uint32_t)nbytes;
}

typedef struct {
  uint32_t plan_idx;
  offset file_offset;
} rdsi_prefetch_entry_t;

static int cmp_prefetch_entry(const void *a, const void *b) {
  const rdsi_prefetch_entry_t *ea = (const rdsi_prefetch_entry_t *)a;
  const rdsi_prefetch_entry_t *eb = (const rdsi_prefetch_entry_t *)b;
  if (ea->file_offset < eb->file_offset)
    return -1;
  if (ea->file_offset > eb->file_offset)
    return 1;
  return (ea->plan_idx < eb->plan_idx) ? -1 : (ea->plan_idx > eb->plan_idx);
}

// Pre-reads backward-jumping REDIR_FILE_BYTES plan entries (e.g. inlined REFSXP
// definitions scattered earlier in the file) in a single monotonic forward pass
// into extractor->lit_pool and converts them to REDIR_LITERAL. This eliminates
// block-cache thrashing and repeated full-stream decompression on compressed
// streams.
static rdsi_return_t prefetch_backward_blocks(rdsi_index_t *index,
                                              rdsi_extractor_t *extractor,
                                              rdsi_input_t *stream,
                                              offset *file_pos_out) {
  rdsi_redir_block_t *blocks = extractor->plan->redir_blocks;
  uint32_t n_blocks = extractor->plan->blocks.n_used;
  offset max_end = 0;
  uint32_t n_back = 0;
  offset total_back_nbytes = 0;

  for (uint32_t i = 0; i < n_blocks; i++) {
    if (blocks[i].redir_type != REDIR_FILE_BYTES)
      continue;
    if (blocks[i].offset < max_end || blocks[i].cache_ref_idx != 0) {
      if (blocks[i].nbytes <= RDSI_PREFETCH_MAX_NBYTES - total_back_nbytes) {
        total_back_nbytes += blocks[i].nbytes;
        n_back++;
      }
    }
    if (blocks[i].offset >= max_end) {
      offset end = blocks[i].offset + blocks[i].nbytes;
      if (end > max_end)
        max_end = end;
    }
  }
  if (n_back == 0) {
    *file_pos_out = UINT64_MAX;
    return RDSI_SUCCESS;
  }

  rdsi_prefetch_entry_t *entries =
      (rdsi_prefetch_entry_t *)malloc((size_t)n_back * sizeof(*entries));
  if (!entries)
    return RDSI_MEM_ERR;

  max_end = 0;
  uint32_t k = 0;
  total_back_nbytes = 0;
  for (uint32_t i = 0; i < n_blocks; i++) {
    if (blocks[i].redir_type != REDIR_FILE_BYTES)
      continue;
    if (blocks[i].offset < max_end || blocks[i].cache_ref_idx != 0) {
      if (blocks[i].nbytes <= RDSI_PREFETCH_MAX_NBYTES - total_back_nbytes) {
        total_back_nbytes += blocks[i].nbytes;
        entries[k].plan_idx = i;
        entries[k].file_offset = blocks[i].offset;
        k++;
      }
    }
    if (blocks[i].offset >= max_end) {
      offset end = blocks[i].offset + blocks[i].nbytes;
      if (end > max_end)
        max_end = end;
    }
  }

  qsort(entries, (size_t)n_back, sizeof(*entries), cmp_prefetch_entry);

  offset cur_pos = UINT64_MAX;
  for (uint32_t j = 0; j < n_back; j++) {
    rdsi_redir_block_t *blk = &blocks[entries[j].plan_idx];
    if (cur_pos != blk->offset) {
      RDSI_FREE_RET_ON_ERR(entries, stream->seek(stream, blk->offset));
      cur_pos = blk->offset;
    }
    offset lit_off =
        rdsi_pool_reserve(&extractor->lit_pool, (int64_t)blk->nbytes);
    if (lit_off == UINT64_MAX) {
      free(entries);
      return RDSI_MEM_ERR;
    }
    RDSI_FREE_RET_ON_ERR(
        entries,
        stream->read(stream, extractor->lit_pool.pool + lit_off, blk->nbytes));
    extractor->lit_pool.pool_nbytes += (int64_t)blk->nbytes;
    if (blk->cache_ref_idx != 0) {
      ref_cache_store(index, blk->cache_ref_idx,
                      extractor->lit_pool.pool + lit_off, blk->nbytes);
      blk->cache_ref_idx = 0;
    }
    cur_pos += blk->nbytes;
    blk->redir_type = REDIR_LITERAL;
    blk->offset = lit_off;
  }

  free(entries);
  *file_pos_out = cur_pos;
  return RDSI_SUCCESS;
}

static rdsi_return_t finish_extractor_init(rdsi_index_t *index,
                                           rdsi_extractor_t *extractor,
                                           rdsi_input_t *stream) {
  offset file_pos = UINT64_MAX;
  RDSI_RET_ON_ERR(prefetch_backward_blocks(index, extractor, stream, &file_pos));
  extractor->cur_offset_in_block = 0;
  extractor->curblock_idx = 0;
  extractor->file_pos = file_pos;
  extractor->stream = stream;
  return RDSI_SUCCESS;
}

static uint32_t find_ref_event_idx(rdsi_index_t *index, offset target_start,
                                   offset target_end) {
  uint32_t n = index->ref_event_table.extent.n_used;
  if (n == 0 || target_start >= target_end)
    return RDSI_NO_IDX;

  const rdsi_ref_event_t *events = index->ref_event_table.events;
  uint32_t lo = 0;
  uint32_t hi = n;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (events[mid].voffset < target_start) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  if (lo < n && events[lo].voffset < target_end)
    return lo;
  return RDSI_NO_IDX;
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

static rdsi_return_t symsxp_literal_to_block(const rdsi_index_t *index,
                                             rdsi_ref_row_t refrow,
                                             rdsi_string_pool_t *lit_pool,
                                             rdsi_redir_block_t *block_out) {
  uint8_t hdr[12];
  serial_mode_t mode = index->header.serial_mode;
  uint32_t char_flags =
      (uint32_t)CHARSXP | ((uint32_t)refrow.char_levels << 12);
  encode_u32((uint32_t)SYMSXP, mode, hdr);
  encode_u32(char_flags, mode, hdr + 4);
  encode_u32((uint32_t)refrow.str_nbytes, mode, hdr + 8);

  offset total = 12u + (offset)refrow.str_nbytes;
  offset lit_off = rdsi_pool_reserve(lit_pool, (int64_t)total);
  if (lit_off == UINT64_MAX)
    return RDSI_MEM_ERR;
  memcpy(lit_pool->pool + lit_off, hdr, 12);
  if (refrow.str_nbytes > 0) {
    memcpy(lit_pool->pool + lit_off + 12,
           index->string_pool.pool + refrow.str_pool_offset,
           (size_t)refrow.str_nbytes);
  }
  lit_pool->pool_nbytes += (int64_t)total;
  *block_out = (rdsi_redir_block_t){
      .redir_type = REDIR_LITERAL, .offset = lit_off, .nbytes = total};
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
      const uint8_t *cached_bytes = NULL;
      uint32_t cached_nbytes = 0;
      if (refrow.ref_kind == SYMSXP &&
          (refrow.sym_flags & RDSI_REF_SYM_SYNTH) &&
          refrow.str_nbytes >= 0) {
        idx_remapper[curevent.ref_idx] = *next_remap_ref_idx;
        *next_remap_ref_idx += 1;
        rdsi_redir_block_t block_out;
        RDSI_RET_ON_ERR(symsxp_literal_to_block(index, refrow,
                                                &extractor->lit_pool,
                                                &block_out));
        RDSI_RET_ON_ERR(append_redir_to_plan(extractor, block_out));
      } else if (ref_cache_lookup(index, curevent.ref_idx, &cached_bytes,
                                  &cached_nbytes)) {
        idx_remapper[curevent.ref_idx] = *next_remap_ref_idx;
        *next_remap_ref_idx += 1;
        offset lit_off;
        RDSI_RET_ON_ERR(rdsi_pool_append(&extractor->lit_pool, cached_bytes,
                                         (int64_t)cached_nbytes, &lit_off));
        RDSI_RET_ON_ERR(append_redir_to_plan(
            extractor, (rdsi_redir_block_t){.redir_type = REDIR_LITERAL,
                                            .offset = lit_off,
                                            .nbytes = cached_nbytes}));
      } else {
        uint32_t blocks_before = extractor->plan->blocks.n_used;
        uint32_t next_ref_before = *next_remap_ref_idx;
        // get all the refs in *that* range
        // first use of this ref in this stream, emit file bytes + remapped
        // literal
        RDSI_RET_ON_ERR(plan_refs_in_range(index, extractor, refrow.ref_voffset,
                                           refrow.ref_end_voffset, idx_remapper,
                                           next_remap_ref_idx));
        if (extractor->plan->blocks.n_used == blocks_before + 1 &&
            *next_remap_ref_idx == next_ref_before + 1) {
          rdsi_redir_block_t *blk =
              &extractor->plan->redir_blocks[blocks_before];
          if (blk->redir_type == REDIR_FILE_BYTES &&
              blk->offset == refrow.ref_voffset &&
              blk->nbytes == refrow.ref_end_voffset - refrow.ref_voffset &&
              blk->nbytes <= RDSI_REF_CACHE_MAX_ENTRY_NBYTES) {
            blk->cache_ref_idx = curevent.ref_idx;
          }
        }
      }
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

/* =========================================================================
 * 2. Object Extraction & Vector / List Slicing
 * ========================================================================= */

offset rdsi_vector_payload_start(rdsi_elt_row_t elt_row) {
  return elt_row.start_voffset + ((elt_row.length > INT32_MAX) ? 16u : 8u);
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

  RDSI_RET_ON_ERR(finish_extractor_init(index, extractor, stream));
  return RDSI_SUCCESS;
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

  RDSI_RET_ON_ERR(finish_extractor_init(index, extractor, stream));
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

static rdsi_return_t find_strsxp_chkpt(const rdsi_index_t *index,
                                       rdsi_elt_row_t strrow, offset target_pos,
                                       offset *chk_pos_out,
                                       offset *chk_voff_out) {
  *chk_pos_out = 0;
  *chk_voff_out = rdsi_vector_payload_start(strrow);

  const rdsi_seek_table_t *reg = &index->strsxp_lookup.strsxp_registry;
  const rdsi_seek_table_t *chkpts = &index->strsxp_lookup.charsxp_chkpts;
  offset strsxp_lookup_idx = scan_seek_table_idx(reg, strrow.start_voffset);
  if (strsxp_lookup_idx == UINT64_MAX) return RDSI_SUCCESS;

  const strsxp_lookup_t *reg_rows = (const strsxp_lookup_t *)reg->seek_data;
  strsxp_lookup_t parent_lookup = reg_rows[strsxp_lookup_idx];
  if (parent_lookup.voffset != strrow.start_voffset) return RDSI_SUCCESS;

  offset next_chkpt = (strsxp_lookup_idx + 1 < reg->n_seek_rows)
                          ? reg_rows[strsxp_lookup_idx + 1].pos_in_strsxp
                          : chkpts->n_seek_rows;
  if (next_chkpt <= parent_lookup.pos_in_strsxp) return RDSI_SUCCESS;

  const rdsi_seek_table_t tmpseek = {
      .seek_data = chkpts->seek_data + parent_lookup.pos_in_strsxp * chkpts->seek_row_bytes,
      .seek_row_bytes = chkpts->seek_row_bytes,
      .n_seek_rows = next_chkpt - parent_lookup.pos_in_strsxp
  };
  offset charsxp_chkpt_idx = scan_seek_table_idx(&tmpseek, target_pos);
  if (charsxp_chkpt_idx == UINT64_MAX) return RDSI_SUCCESS;

  charsxp_lookup_t charsxp_chkpt = ((const charsxp_lookup_t *)tmpseek.seek_data)[charsxp_chkpt_idx];
  if (charsxp_chkpt.pos_in_string > target_pos) return RDSI_INTERNAL_ERR;
  *chk_pos_out = charsxp_chkpt.pos_in_string;
  *chk_voff_out = charsxp_chkpt.voffset;
  return RDSI_SUCCESS;
}

rdsi_return_t string_elt_seek(rdsi_index_t *index, rdsi_input_t *stream, uint32_t elt_idx,
                              offset str_pos, offset *out) {
  if (!out) return RDSI_FORMAT_ERR;
  rdsi_elt_row_t strrow = index->elt_table.elt_table[elt_idx];
  if (RDS_SXPTYPE(strrow.packed_flags) != STRSXP) return RDSI_INTERNAL_ERR;

  offset start_i = 0;
  offset seek_voff = 0;
  RDSI_RET_ON_ERR(find_strsxp_chkpt(index, strrow, str_pos, &start_i, &seek_voff));

  RDSI_RET_ON_ERR(stream->seek(stream, seek_voff));
  offset pos_in_char = 0;
  for (offset i = start_i; i < str_pos; i++) {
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
  if (RDS_SXPTYPE(strrow.packed_flags) != STRSXP) return RDSI_UNSUPPORTED_ERR;
  if (strrow.length < 0 || str_pos > (offset)strrow.length ||
      n_elts > (offset)strrow.length - str_pos)
    return RDSI_FORMAT_ERR;

  RDSI_RET_ON_ERR(init_extractor_header(index, stream, extractor));
  RDSI_RET_ON_ERR(emit_container_header(extractor, index->header.serial_mode,
                                        STRSXP, n_elts));
  offset byte_start = 0, byte_end = 0;
  offset end_pos = str_pos + n_elts;
  RDSI_RET_ON_ERR(string_elt_seek(index, stream, elt_idx, str_pos, &byte_start));
  if (n_elts == 0) {
    byte_end = byte_start;
  } else if (end_pos == (offset)strrow.length) {
    byte_end = strrow.body_end_voffset;
  } else {
    offset end_chk_i = 0, end_chk_voff = 0;
    RDSI_RET_ON_ERR(find_strsxp_chkpt(index, strrow, end_pos, &end_chk_i, &end_chk_voff));
    offset scan_i = str_pos;
    if (end_chk_i > str_pos) {
      RDSI_RET_ON_ERR(stream->seek(stream, end_chk_voff));
      scan_i = end_chk_i;
    }
    offset pos_in_char = 0;
    for (offset i = scan_i; i < end_pos; i++) {
      RDSI_RET_ON_ERR(handle_one_charsxp(stream, strrow, &pos_in_char));
    }
    byte_end = stream->position(stream);
  }
  RDSI_RET_ON_ERR(append_redir_to_plan(extractor, (rdsi_redir_block_t){.redir_type = REDIR_FILE_BYTES, .offset = byte_start, .nbytes = byte_end - byte_start}));
  RDSI_RET_ON_ERR(finish_extractor_init(index, extractor, stream));
  return RDSI_SUCCESS;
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
