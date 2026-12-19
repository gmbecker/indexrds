#include "indexrds.h"

static const rdsi_seek_header_t *scan_seek_table(rdsi_seek_table_t *seek, offset target);

#define RDSI_RESET_ZLIB_INBUFF(stream) do { \
    if ((stream)->strm.avail_in != 0) return RDSI_READ_ERR; \
    size_t new_avail = fread((stream)->inbuf, 1, sizeof((stream)->inbuf), (stream)->fp); \
    if (new_avail == 0) return RDSI_READ_ERR; \
    (stream)->strm.avail_in = (uInt) new_avail; \
    (stream)->strm.next_in = (stream)->inbuf; \
} while (0)

static inline void zran_update_window(uint8_t window[ZRAN_WINDOW_SIZE],
                                      offset totout_before,
                                      const uint8_t *src, size_t len) {
    if (len == 0) return;
    if (len >= (size_t)(ZRAN_WINDOW_SIZE)) {
        src += len - (size_t)(ZRAN_WINDOW_SIZE);
        totout_before += len - (size_t)(ZRAN_WINDOW_SIZE);
        len = (size_t)(ZRAN_WINDOW_SIZE);
    }
    size_t pos = (size_t)(totout_before % (offset)(ZRAN_WINDOW_SIZE));
    size_t first = (size_t)(ZRAN_WINDOW_SIZE) - pos;
    if (first > len) first = len;
    memcpy(window + pos, src, first);
    if (len > first) {
        memcpy(window, src + first, len - first);
    }
}

static rdsi_return_t append_seek_row(rdsi_seek_table_t *st, const void *new_seek_dat, offset nbytes) {
    if (!st || nbytes != st->seek_row_bytes) return RDSI_INTERNAL_ERR;
    rdsi_return_t failure;
    offset newmax = st->max_n_seek_rows;
    st->seek_data = (uint8_t *)rdsi_grow_array(st->seek_data, st->n_seek_rows, st->max_n_seek_rows,
                                               1, (size_t)nbytes, 64, INT32_MAX, &newmax, &failure);
    RDSI_RET_ON_ERR(failure);
    st->max_n_seek_rows = newmax;
    memcpy(st->seek_data + (st->n_seek_rows * st->seek_row_bytes), new_seek_dat, (size_t)nbytes);
    st->n_seek_rows++;
    return RDSI_SUCCESS;
}

static rdsi_return_t zran_maybe_checkpoint(rdsi_input_t *stream, int zret) {
    zran_stream_t *zstream = (zran_stream_t *)stream->stream;
    z_stream *strm = &zstream->strm;
    rdsi_seek_table_t *st = zstream->seek_table;
    if (zstream->indexing && st != NULL &&
        zret == Z_OK &&
        (strm->data_type & 128) && !(strm->data_type & 64) &&
        (st->n_seek_rows == 0 ||
         zstream->totout - zstream->last_checkpoint_pos >= zstream->span_size)) {
        rdsi_zran_point_t pt;
        memset(&pt, 0, sizeof(pt));
        pt.hdr.raw_offset  = zstream->totout;
        pt.hdr.comp_offset = zstream->totin;
        pt.bits            = (uint8_t)(strm->data_type & 7);
        if (zstream->totout >= (offset)(ZRAN_WINDOW_SIZE)) {
            size_t wpos = (size_t)(zstream->totout % (offset)(ZRAN_WINDOW_SIZE));
            size_t tail = (size_t)(ZRAN_WINDOW_SIZE) - wpos;
            memcpy(pt.window,        zstream->window + wpos, tail);
            memcpy(pt.window + tail, zstream->window,        wpos);
        } else if (zstream->totout > 0) {
            memcpy(pt.window, zstream->window, (size_t)zstream->totout);
        }
        RDSI_RET_ON_ERR(append_seek_row(st, &pt, sizeof(pt)));
        zstream->last_checkpoint_pos = zstream->totout;
    }
    return RDSI_SUCCESS;
}

// read and skip internals
static rdsi_return_t advance_zran(rdsi_input_t *in, uint8_t *dest, offset n) {
    bool window_dest = (dest == NULL);
    zran_stream_t *stream = (zran_stream_t *)in->stream;
    z_stream *zstream = &stream->strm;
    offset remaining = n;
    offset pos;
    offset chunk_max;
    int flush_mode = stream->indexing ? Z_BLOCK : Z_NO_FLUSH;

    while (remaining > 0) {
        if (zstream->avail_in == 0) {
            RDSI_RESET_ZLIB_INBUFF(stream);
        }
        pos = stream->totout % (offset)(ZRAN_WINDOW_SIZE);
        chunk_max = window_dest ? (offset)(ZRAN_WINDOW_SIZE) - pos : (offset)UINT_MAX;

        uInt chunk = (remaining > chunk_max) ? (uInt)chunk_max : (uInt)remaining;
        uInt in_before = zstream->avail_in;
        zstream->next_out = window_dest ? (Bytef *)(stream->window + pos) : (Bytef *)dest;
        zstream->avail_out = chunk;

        int zret = inflate(zstream, flush_mode);
        // Z_BUF_ERROR is non-fatal when avail_in == 0 (checked below)
        if (zret < 0 && zret != Z_BUF_ERROR) return RDSI_READ_ERR;
        uInt produced = chunk - zstream->avail_out;
        stream->totin += (offset)(in_before - zstream->avail_in);
        if (produced > 0) {
            if (!window_dest) {
                zran_update_window(stream->window, stream->totout, dest, produced);
                dest += produced;
            }
            stream->totout += (offset)produced;
            in->pos += (offset)produced;
            remaining -= produced;
        }
        RDSI_RET_ON_ERR(zran_maybe_checkpoint(in, zret));

        if (zret == Z_STREAM_END) {
            if (remaining == 0) break;
            // handle concatenated gzip members (e.g. BGZF)
            if (zstream->avail_in == 0) {
                size_t got = fread(stream->inbuf, 1, sizeof(stream->inbuf), stream->fp);
                if (got == 0) return RDSI_READ_ERR;
                zstream->next_in = stream->inbuf;
                zstream->avail_in = (uInt)got;
            }
            if (inflateReset(zstream) != Z_OK) return RDSI_READ_ERR;
        } else if (zret != Z_OK && !(zret == Z_BUF_ERROR && zstream->avail_in == 0)) {
            return RDSI_READ_ERR;
        }
    }
    return RDSI_SUCCESS;
}

rdsi_return_t skip_zran(void *rdsi_in, offset n) {
    return advance_zran((rdsi_input_t *)rdsi_in, NULL, n);
}

rdsi_return_t read_zran(void *rdsi_in, void *out, offset n) {
    return advance_zran((rdsi_input_t *)rdsi_in, (uint8_t *)out, n);
}

rdsi_return_t seek_zran(void *rdsi_in, offset target) {
    zran_stream_t *stream = ((rdsi_input_t *)rdsi_in)->stream;
    if (((rdsi_input_t*)rdsi_in)->position(rdsi_in) == target) return RDSI_SUCCESS;
    const rdsi_zran_point_t *seekpt = (const rdsi_zran_point_t *)scan_seek_table(stream->seek_table, target);
    if (!seekpt) return RDSI_READ_ERR;
    offset cur_pos = ((rdsi_input_t *)rdsi_in)->pos;
    if (target > cur_pos && seekpt->hdr.raw_offset <= cur_pos) {
        return skip_zran(rdsi_in, target - cur_pos);
    }
    offset seek_comp = seekpt->hdr.comp_offset - (seekpt->bits ? 1 : 0);
    if (RDSI_FSEEK(stream->fp, (int64_t) seek_comp, SEEK_SET) != 0) return RDSI_READ_ERR;
    if (inflateReset2(&(stream->strm), -15) != Z_OK) return RDSI_READ_ERR;
    stream->strm.avail_in = 0;
    stream->strm.next_in  = Z_NULL;
    if (seekpt->bits > 0) {
    int ch = fgetc(stream->fp);
    if (ch == EOF) return RDSI_READ_ERR;
    if (inflatePrime(&(stream->strm), seekpt->bits, ch >> (8 - seekpt->bits)) != Z_OK)
        return RDSI_READ_ERR;
    }

    if (seekpt->hdr.raw_offset > 0) {
    uInt dict_len = (seekpt->hdr.raw_offset < (offset)(ZRAN_WINDOW_SIZE))
                        ? (uInt)seekpt->hdr.raw_offset
                        : (uInt)(ZRAN_WINDOW_SIZE);
    if (inflateSetDictionary(&stream->strm, seekpt->window, dict_len) != Z_OK)
        return RDSI_READ_ERR;
}
    stream->totin  = seekpt->hdr.comp_offset;
    stream->totout = seekpt->hdr.raw_offset;
    ((rdsi_input_t*)rdsi_in)->pos = seekpt->hdr.raw_offset;
    if (target > seekpt->hdr.raw_offset) {
        return skip_zran(rdsi_in, target - seekpt->hdr.raw_offset);
    }
    return RDSI_SUCCESS;
}


// [0] == 0x1f & [1] = 0x8b => gzip magic number
// [2] == 0x08 => DEFLATE compression
// [3] & 0x04 => XLEN extra subfields set (required for BGZF)

#define VALID_BGZF_BLOCK_HEADER(inbuf) ((inbuf)[0] == 0x1f && (inbuf)[1] == 0x8b && (inbuf)[2] == 0x08 && ((inbuf)[3] & 0x04))

static rdsi_return_t bgzf_read_block_header(bgzf_stream_t *stream,
                                            uint32_t *hdr_len_out,
                                            uint32_t *comp_len_out) {
    // Read 12-byte gzip header prefix + XLEN extra subfields to find BSIZE
    if (fread(stream->inbuf, 1, 12, stream->fp) != 12) return RDSI_READ_ERR;
    if (!VALID_BGZF_BLOCK_HEADER(stream->inbuf)) return RDSI_FORMAT_ERR;
    uint16_t xlen = (uint16_t)stream->inbuf[10] | ((uint16_t)stream->inbuf[11] << 8);
    uint32_t hdr_len = 12u + (uint32_t)xlen;
    // 8u for the 8bit CRC32 + ISIZE block footer
    // so this would mean no room for any compressed bytes
    if (hdr_len + 8u > BGZF_BLOCK_SIZE) return RDSI_FORMAT_ERR;
    // read the FEXTRA fields (xlen bytes) into buffer right
    // after the fixed width 12 byte header
    if (xlen > 0 && fread(stream->inbuf + 12, 1, xlen, stream->fp) != xlen) {
        return RDSI_READ_ERR;
    }

    bool found_bc = false;
    uint16_t bsize = 0;
    for (uint32_t off = 12; off + 4u <= hdr_len; ) {
        uint16_t slen = (uint16_t)stream->inbuf[off + 2] | ((uint16_t)stream->inbuf[off + 3] << 8);
        if (off + 4u + slen > hdr_len) return RDSI_FORMAT_ERR;
        if (stream->inbuf[off] == 'B' && stream->inbuf[off + 1] == 'C' && slen == 2) {
            bsize = (uint16_t)stream->inbuf[off + 4] | ((uint16_t)stream->inbuf[off + 5] << 8);
            found_bc = true;
            break;
        }
        off += 4u + slen;
    }
    if (!found_bc) return RDSI_FORMAT_ERR;

    uint32_t comp_len = (uint32_t)bsize + 1u;
    if (comp_len < hdr_len + 8u || comp_len > BGZF_BLOCK_SIZE) return RDSI_FORMAT_ERR;

    *hdr_len_out = hdr_len;
    *comp_len_out = comp_len;
    return RDSI_SUCCESS;
}

static rdsi_return_t bgzf_inflate_block(bgzf_stream_t *stream,
                                        uint32_t comp_len,
                                        offset *nbytes_out) {
    if (inflateReset2(&stream->strm, 31) != Z_OK) return RDSI_READ_ERR;
    stream->strm.next_in   = stream->inbuf;
    stream->strm.avail_in  = (uInt)comp_len;
    stream->strm.next_out  = stream->outbuf;
    stream->strm.avail_out = BGZF_BLOCK_SIZE;
    int zret = inflate(&stream->strm, Z_FINISH);
    if (zret != Z_STREAM_END) return RDSI_READ_ERR;

    offset nbytes = (offset)(BGZF_BLOCK_SIZE - stream->strm.avail_out);
    if (nbytes == 0) return RDSI_READ_ERR; // BGZF empty EOF block
    *nbytes_out = nbytes;
    return RDSI_SUCCESS;
}

static rdsi_return_t bgzf_record_block_state(bgzf_stream_t *stream,
                                             uint32_t comp_len,
                                             offset nbytes,
                                             bool loaded) {
    stream->block_comp_start = stream->next_comp_block;
    stream->block_raw_start  = stream->next_raw_block;
    stream->next_comp_block  = stream->block_comp_start + (offset)comp_len;
    stream->next_raw_block   = stream->block_raw_start + nbytes;
    stream->block_nbytes     = loaded ? nbytes : 0;
    stream->out_pos          = 0;

    if (stream->indexing && stream->seek_table != NULL) {
        rdsi_bgzf_point_t pt = {
            .hdr = {
                .raw_offset  = stream->block_raw_start,
                .comp_offset = stream->block_comp_start
            }
        };
        RDSI_RET_ON_ERR(append_seek_row(stream->seek_table, &pt, sizeof(pt)));
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t load_next_bgzf_block(bgzf_stream_t *stream) {
    uint32_t hdr_len = 0, comp_len = 0;
    RDSI_RET_ON_ERR(bgzf_read_block_header(stream, &hdr_len, &comp_len));

    uint32_t body_len = comp_len - hdr_len;
    if (fread(stream->inbuf + hdr_len, 1, body_len, stream->fp) != body_len) {
        return RDSI_READ_ERR;
    }

    offset nbytes = 0;
    RDSI_RET_ON_ERR(bgzf_inflate_block(stream, comp_len, &nbytes));
    return bgzf_record_block_state(stream, comp_len, nbytes, true);
}

static rdsi_return_t bgzf_skip_block(bgzf_stream_t *stream) {
    uint32_t hdr_len = 0, comp_len = 0;
    RDSI_RET_ON_ERR(bgzf_read_block_header(stream, &hdr_len, &comp_len));

    // Seek to 4-byte little-endian ISIZE at the end of the block
    if (RDSI_FSEEK(stream->fp, (int64_t)(comp_len - hdr_len - 4u), SEEK_CUR) != 0) {
        return RDSI_READ_ERR;
    }
    uint8_t isize_buf[4];
    if (fread(isize_buf, 1, 4, stream->fp) != 4) return RDSI_READ_ERR;
    uint32_t isize = (uint32_t)isize_buf[0] |
                     ((uint32_t)isize_buf[1] << 8) |
                     ((uint32_t)isize_buf[2] << 16) |
                     ((uint32_t)isize_buf[3] << 24);
    if (isize == 0) return RDSI_READ_ERR; // BGZF empty EOF block

    // fp is now parked at the start of the next block
    return bgzf_record_block_state(stream, comp_len, (offset)isize, false);
}

#define BGZF_LOAD_NEXT_BLOCK(stream) RDSI_RET_ON_ERR(load_next_bgzf_block(stream))
#define BGZF_IDX_IN_BLOCK(stream, n) (((stream)->block_nbytes > 0) && ((n) >= (stream)->block_raw_start) && ((n) < ((stream)->block_raw_start + (stream)->block_nbytes)))
#define BGZF_SET_POS_IN_BLOCK(in, target) do { \
    rdsi_input_t *_rdsi_in = (rdsi_input_t *)(in); \
    bgzf_stream_t *_bgzf_strm = (bgzf_stream_t *)_rdsi_in->stream; \
    _bgzf_strm->out_pos = (target) - _bgzf_strm->block_raw_start; \
    _rdsi_in->pos = (target); \
} while (0)


rdsi_return_t read_bgzf(void *rdsi_in, void *dest, offset nbytes) {
    rdsi_input_t *in = (rdsi_input_t *)rdsi_in;
    bgzf_stream_t *stream = (bgzf_stream_t *)in->stream;
    uint32_t cur_avail;
    offset orignbytes = nbytes;
    offset towrite = 0;
    while (nbytes > 0) {
      if (!BGZF_IDX_IN_BLOCK(stream, in->pos)) {
        BGZF_LOAD_NEXT_BLOCK(stream);
      }
      cur_avail =  stream->block_nbytes - stream->out_pos;
      if (cur_avail > 0) {
        towrite = (cur_avail < nbytes)? cur_avail : nbytes;
        memcpy((uint8_t *)dest + (orignbytes - nbytes), stream->outbuf + stream->out_pos, towrite);
        stream->out_pos += towrite;
        in->pos += towrite;
        nbytes -= towrite;
      }
    }
    return RDSI_SUCCESS;
}

rdsi_return_t seek_bgzf(void *rdsi_in, offset n) {
    bgzf_stream_t *stream =(bgzf_stream_t *)( ((rdsi_input_t *)rdsi_in)->stream);
 
    if (BGZF_IDX_IN_BLOCK(stream,n)) {
      BGZF_SET_POS_IN_BLOCK(rdsi_in, n);
      return RDSI_SUCCESS;
    }
    // find the block we need
    const rdsi_seek_header_t *hdr = scan_seek_table(stream->seek_table, n);
    if (!hdr) return RDSI_READ_ERR;
 

    offset foffset = hdr->comp_offset;
    int fseekret = RDSI_FSEEK(stream->fp, foffset, SEEK_SET);
    if (fseekret != 0) return RDSI_READ_ERR;
    stream->next_comp_block = foffset;
    stream->next_raw_block = hdr->raw_offset;
    BGZF_LOAD_NEXT_BLOCK(stream);
    if (!BGZF_IDX_IN_BLOCK(stream, n)) return RDSI_READ_ERR;
    BGZF_SET_POS_IN_BLOCK(rdsi_in, n);
    return RDSI_SUCCESS;
}

rdsi_return_t skip_bgzf(void *rdsi_in, offset n) {
    if (n == 0) return RDSI_SUCCESS;
    offset pos = ((rdsi_input_t *)rdsi_in)->pos;
    if (n > UINT64_MAX - pos) return RDSI_READ_ERR;
    bgzf_stream_t *stream =(bgzf_stream_t *)( ((rdsi_input_t *)rdsi_in)->stream);
    if (!stream->indexing) return seek_bgzf(rdsi_in, pos + n);
    offset target = pos + n;
    // the -1 turns target <  to target <=
    if (BGZF_IDX_IN_BLOCK(stream, target - 1)) {
      BGZF_SET_POS_IN_BLOCK(rdsi_in, target);
      return RDSI_SUCCESS;
    }
    // step through blocks with no inflating
    // until we arrive at the one with target (or EOF)
    while (target > stream->next_raw_block) {
        RDSI_RET_ON_ERR(bgzf_skip_block(stream));
    }

    if (target == stream->next_raw_block) {
        ((rdsi_input_t *)rdsi_in)->pos = target;
        return RDSI_SUCCESS;
    }
    // Target landed mid-block; block is already recorded in seek_table
    stream->indexing = false;
    rdsi_return_t rc = seek_bgzf(rdsi_in, target);
    stream->indexing = true;
    return rc;
}


#define SEEK_PT_HEADER(seek_tab, idx, hdrvar) do {\
    hdrvar = (rdsi_seek_header_t *)((seek_tab)->seek_data + (idx) * (seek_tab)->seek_row_bytes); \
} while(0)


// binary search by raw offset for highest checkpoint before target
static const rdsi_seek_header_t *scan_seek_table(rdsi_seek_table_t *seek, offset target) {
    if (!seek || !seek->seek_data) return NULL;
    offset low, high;
    low = 0;
    high = seek->n_seek_rows;
    if (high == 0) return NULL;
    rdsi_seek_header_t *hdr;
    // binary search through available checkpoints for
    // latest one before target
    while (low + 1 < high) {
        SEEK_PT_HEADER(seek, (low + high)/2, hdr);
        if (hdr->raw_offset <= target) low =  (low + high)/2;
        else high = (low + high)/2;
    }
    SEEK_PT_HEADER(seek, (low + high)/2, hdr);
    // we didn't find one
    if (hdr->raw_offset > target) return NULL;
    return (const rdsi_seek_header_t *)hdr;
}