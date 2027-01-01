#include "indexrds.h"
#include <bzlib.h>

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

rdsi_return_t append_seek_row(rdsi_seek_table_t *st, const void *new_seek_dat, offset nbytes) {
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
    if (fread(stream->inbuf, 1, 12, stream->base.fp) != 12) return RDSI_READ_ERR;
    if (!VALID_BGZF_BLOCK_HEADER(stream->inbuf)) return RDSI_FORMAT_ERR;
    uint16_t xlen = decode_u16_le(stream->inbuf + 10);
    uint32_t hdr_len = 12u + (uint32_t)xlen;
    // 8u for the 8bit CRC32 + ISIZE block footer
    // so this would mean no room for any compressed bytes
    if (hdr_len + 8u > BGZF_BLOCK_SIZE) return RDSI_FORMAT_ERR;
    // read the FEXTRA fields (xlen bytes) into buffer right
    // after the fixed width 12 byte header
    if (xlen > 0 && fread(stream->inbuf + 12, 1, xlen, stream->base.fp) != xlen) {
        return RDSI_READ_ERR;
    }

    bool found_bc = false;
    uint16_t bsize = 0;
    for (uint32_t off = 12; off + 4u <= hdr_len; ) {
        uint16_t slen = decode_u16_le(stream->inbuf + off + 2);
        if (off + 4u + slen > hdr_len) return RDSI_FORMAT_ERR;
        if (stream->inbuf[off] == 'B' && stream->inbuf[off + 1] == 'C' && slen == 2) {
            bsize = decode_u16_le(stream->inbuf + off + 4);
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
    if (BGZF_BLOCK_SIZE > stream->base.max_outbuf_nbytes) {
        rdsi_return_t err = RDSI_SUCCESS;
        RDSI_MAYBE_GROW_RAW(stream->base.outbuf, 0, stream->base.max_outbuf_nbytes,
                            BGZF_BLOCK_SIZE, BGZF_BLOCK_SIZE, err);
        RDSI_RET_ON_ERR(err);
    }
    if (inflateReset2(&stream->strm, 31) != Z_OK) return RDSI_READ_ERR;
    stream->strm.next_in   = stream->inbuf;
    stream->strm.avail_in  = (uInt)comp_len;
    stream->strm.next_out  = stream->base.outbuf;
    stream->strm.avail_out = BGZF_BLOCK_SIZE;
    int zret = inflate(&stream->strm, Z_FINISH);
    if (zret != Z_STREAM_END) return RDSI_READ_ERR;

    offset nbytes = (offset)(BGZF_BLOCK_SIZE - stream->strm.avail_out);
    if (nbytes == 0) return RDSI_READ_ERR; // BGZF empty EOF block
    *nbytes_out = nbytes;
    return RDSI_SUCCESS;
}

static rdsi_return_t bgzf_record_block_state(rdsi_block_stream_t *base,
                                             uint32_t comp_len,
                                             offset nbytes,
                                             bool loaded) {
    base->block_comp_start = base->next_comp_block;
    base->block_raw_start  = base->next_raw_block;
    base->next_comp_block  = base->block_comp_start + (offset)comp_len;
    base->next_raw_block   = base->block_raw_start + nbytes;
    base->block_nbytes     = loaded ? nbytes : 0;

    if (base->indexing && base->seek_table != NULL) {
        rdsi_bgzf_point_t pt = {
            .hdr = {
                .raw_offset  = base->block_raw_start,
                .comp_offset = base->block_comp_start
            }
        };
        RDSI_RET_ON_ERR(append_seek_row(base->seek_table, &pt, sizeof(pt)));
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t load_next_bgzf_block(rdsi_block_stream_t *base) {
    bgzf_stream_t *stream = (bgzf_stream_t *)base;
    uint32_t hdr_len = 0, comp_len = 0;
    RDSI_RET_ON_ERR(bgzf_read_block_header(stream, &hdr_len, &comp_len));

    uint32_t body_len = comp_len - hdr_len;
    if (fread(stream->inbuf + hdr_len, 1, body_len, base->fp) != body_len) {
        return RDSI_READ_ERR;
    }

    offset nbytes = 0;
    RDSI_RET_ON_ERR(bgzf_inflate_block(stream, comp_len, &nbytes));
    return bgzf_record_block_state(base, comp_len, nbytes, true);
}

static rdsi_return_t bgzf_skip_block(rdsi_block_stream_t *base) {
    bgzf_stream_t *stream = (bgzf_stream_t *)base;
    uint32_t hdr_len = 0, comp_len = 0;
    RDSI_RET_ON_ERR(bgzf_read_block_header(stream, &hdr_len, &comp_len));

    // Seek to 4-byte little-endian ISIZE at the end of the block
    if (RDSI_FSEEK(base->fp, (int64_t)(comp_len - hdr_len - 4u), SEEK_CUR) != 0) {
        return RDSI_READ_ERR;
    }
    uint8_t isize_buf[4];
    if (fread(isize_buf, 1, 4, base->fp) != 4) return RDSI_READ_ERR;
    uint32_t isize = decode_u32_le(isize_buf);
    if (isize == 0) return RDSI_READ_ERR; // BGZF empty EOF block

    // fp is now parked at the start of the next block
    return bgzf_record_block_state(base, comp_len, (offset)isize, false);
}

static rdsi_return_t bgzf_seek_comp_pos(rdsi_block_stream_t *base,
                                        const rdsi_seek_header_t *hdr) {
    if (RDSI_FSEEK(base->fp, (int64_t)hdr->comp_offset, SEEK_SET) != 0) {
        return RDSI_READ_ERR;
    }
    return RDSI_SUCCESS;
}

void bgzf_init_block_stream(bgzf_stream_t *bstream, FILE *fp) {
    bstream->base.fp = fp;
    bstream->base.outbuf = NULL;
    bstream->base.indexing = false;
    bstream->base.load_next_block = &load_next_bgzf_block;
    bstream->base.skip_block = &bgzf_skip_block;
    bstream->base.seek_comp_pos = &bgzf_seek_comp_pos;
}

void rdsi_block_cache_free(rdsi_block_stream_t *base) {
    if (!base) return;
    for (int i = 0; i < RDSI_BLOCK_CACHE_SLOTS; i++) {
        free(base->slots[i].buf);
        base->slots[i] = (rdsi_block_slot_t){0};
    }
    base->outbuf = NULL;
    base->max_outbuf_nbytes = 0;
    base->cur_slot = 0;
    base->cache_tick = 0;
    base->has_live_block = false;
}

#define SLOT_CONTAINS(s, pos) \
    (((s)->nbytes > 0) && ((pos) >= (s)->raw_start) && ((pos) < (s)->raw_start + (s)->nbytes))

static bool block_cache_hit(rdsi_block_stream_t *stream, offset target) {
    for (int i = 0; i < RDSI_BLOCK_CACHE_SLOTS; i++) {
        if (SLOT_CONTAINS(&stream->slots[i], target)) {
            stream->cache_tick++;
            stream->slots[i].lru_tick = stream->cache_tick;
            stream->cur_slot = i;
            return true;
        }
    }
    return false;
}

static int block_cache_pick_victim(const rdsi_block_stream_t *stream) {
    if (stream->indexing) return 0;
    int victim = 0;
    uint64_t oldest_tick = UINT64_MAX;
    for (int i = 0; i < RDSI_BLOCK_CACHE_SLOTS; i++) {
        if (stream->slots[i].nbytes == 0) return i;
        if (stream->slots[i].lru_tick < oldest_tick) {
            oldest_tick = stream->slots[i].lru_tick;
            victim = i;
        }
    }
    return victim;
}

static rdsi_return_t block_load_into_slot(rdsi_block_stream_t *stream, int slot_idx) {
    rdsi_block_slot_t *s = &stream->slots[slot_idx];
    stream->outbuf = s->buf;
    stream->max_outbuf_nbytes = s->max_nbytes;
    rdsi_return_t rc = stream->load_next_block(stream);
    s->buf = stream->outbuf;
    s->max_nbytes = stream->max_outbuf_nbytes;
    if (rc != RDSI_SUCCESS) {
        s->nbytes = 0;
        stream->has_live_block = false;
        return rc;
    }
    s->raw_start = stream->block_raw_start;
    s->nbytes = stream->block_nbytes;
    stream->cache_tick++;
    s->lru_tick = stream->cache_tick;
    stream->cur_slot = slot_idx;
    stream->has_live_block = (s->nbytes > 0);
    return RDSI_SUCCESS;
}

rdsi_return_t read_block_stream(void *rdsi_in, void *dest, offset nbytes) {
    rdsi_input_t *in = (rdsi_input_t *)rdsi_in;
    rdsi_block_stream_t *stream = (rdsi_block_stream_t *)in->stream;
    offset orignbytes = nbytes;
    while (nbytes > 0) {
        if (!SLOT_CONTAINS(&stream->slots[stream->cur_slot], in->pos)) {
            if (!block_cache_hit(stream, in->pos)) {
                if (in->pos == stream->next_raw_block) {
                    RDSI_RET_ON_ERR(block_load_into_slot(stream, block_cache_pick_victim(stream)));
                } else {
                    RDSI_RET_ON_ERR(seek_block_stream(rdsi_in, in->pos));
                    continue;
                }
            }
        }
        rdsi_block_slot_t *s = &stream->slots[stream->cur_slot];
        offset off = in->pos - s->raw_start;
        offset avail = s->nbytes - off;
        offset take = (avail < nbytes) ? avail : nbytes;
        memcpy((uint8_t *)dest + (orignbytes - nbytes), s->buf + off, (size_t)take);
        in->pos += take;
        nbytes -= take;
    }
    return RDSI_SUCCESS;
}

rdsi_return_t seek_block_stream(void *rdsi_in, offset n) {
    rdsi_block_stream_t *stream = (rdsi_block_stream_t *)(((rdsi_input_t *)rdsi_in)->stream);

    if (block_cache_hit(stream, n)) {
        ((rdsi_input_t *)rdsi_in)->pos = n;
        return RDSI_SUCCESS;
    }
    const rdsi_seek_header_t *hdr = scan_seek_table(stream->seek_table, n);
    if (!hdr) return RDSI_READ_ERR;

    bool same_block_forward = (stream->has_live_block &&
                               hdr->comp_offset == stream->block_comp_start &&
                               n >= stream->next_raw_block);
    if (!same_block_forward) {
        RDSI_RET_ON_ERR(stream->seek_comp_pos(stream, hdr));
        stream->next_comp_block = hdr->comp_offset;
        stream->next_raw_block = hdr->raw_offset;
        stream->has_live_block = false;
    }
    int victim = block_cache_pick_victim(stream);
    while (1) {
        RDSI_RET_ON_ERR(block_load_into_slot(stream, victim));
        rdsi_block_slot_t *s = &stream->slots[victim];
        if (s->nbytes == 0 || s->raw_start > n)
            return RDSI_READ_ERR;
        if (n < s->raw_start + s->nbytes)
            break;
    }
    ((rdsi_input_t *)rdsi_in)->pos = n;
    return RDSI_SUCCESS;
}

rdsi_return_t skip_block_stream(void *rdsi_in, offset n) {
    if (n == 0) return RDSI_SUCCESS;
    offset pos = ((rdsi_input_t *)rdsi_in)->pos;
    if (n > UINT64_MAX - pos) return RDSI_READ_ERR;
    rdsi_block_stream_t *stream = (rdsi_block_stream_t *)(((rdsi_input_t *)rdsi_in)->stream);
    if (!stream->indexing) return seek_block_stream(rdsi_in, pos + n);
    offset target = pos + n;
    // the -1 turns target <  to target <=
    if (SLOT_CONTAINS(&stream->slots[stream->cur_slot], target - 1)) {
        ((rdsi_input_t *)rdsi_in)->pos = target;
        return RDSI_SUCCESS;
    }
    // step through blocks (without inflating if codec provides skip_block)
    // until we arrive at the one with target (or EOF)
    while (target > stream->next_raw_block) {
        rdsi_return_t rc;
        if (stream->skip_block) {
            stream->slots[0].nbytes = 0;
            stream->has_live_block = false;
            rc = stream->skip_block(stream);
        } else {
            rc = block_load_into_slot(stream, 0);
        }
        RDSI_RET_ON_ERR(rc);
    }

    if (target == stream->next_raw_block) {
        ((rdsi_input_t *)rdsi_in)->pos = target;
        return RDSI_SUCCESS;
    }
    // Target landed mid-block; block is already recorded in seek_table
    stream->indexing = false;
    rdsi_return_t rc = seek_block_stream(rdsi_in, target);
    stream->indexing = true;
    return rc;
}


// binary search by raw offset for index of highest checkpoint <= target.
// returns UINT64_MAX if empty or row 0 already exceeds target.
offset scan_seek_table_idx(const rdsi_seek_table_t *seek, offset target) {
    if (!seek || !seek->seek_data || seek->n_seek_rows == 0 ||
        seek->seek_row_bytes < sizeof(offset))
        return UINT64_MAX;
    offset low = 0;
    offset high = seek->n_seek_rows;
    offset key = 0;
    while (low + 1 < high) {
        offset mid = low + (high - low) / 2;
        memcpy(&key, seek->seek_data + mid * seek->seek_row_bytes, sizeof(key));
        if (key <= target) low = mid;
        else high = mid;
    }
    memcpy(&key, seek->seek_data + low * seek->seek_row_bytes, sizeof(key));
    if (key > target) return UINT64_MAX;
    return low;
}

// binary search by raw offset for highest checkpoint before target
const rdsi_seek_header_t *scan_seek_table(rdsi_seek_table_t *seek, offset target) {
    offset row_idx = scan_seek_table_idx(seek, target);
    if (row_idx == UINT64_MAX) return NULL;
    return (const rdsi_seek_header_t *)(seek->seek_data + row_idx * seek->seek_row_bytes);
}

static rdsi_return_t bz2_seek_comp_pos(rdsi_block_stream_t *base, const rdsi_seek_header_t *hdr) {
    if (!base || !hdr) return RDSI_READ_ERR;
    const rdsi_bz2_point_t *bzpt = (const rdsi_bz2_point_t *)hdr;
    if (bzpt->bits >= 8) return RDSI_FORMAT_ERR;
    bz2_stream_t *bz = (bz2_stream_t *)base;
    int seekret = RDSI_FSEEK(base->fp, (int64_t)bzpt->hdr.comp_offset, SEEK_SET);
    if (seekret) return RDSI_READ_ERR;
    bz->in_pos = 0;
    bz->in_nbytes = 0;
    bz->next_bit_offset = bzpt->bits;
    return RDSI_SUCCESS;
}



static rdsi_return_t bz2_record_block_state(bz2_stream_t *bz,
                                            offset next_comp_byte,
                                            uint8_t next_bit,
                                            offset nbytes) {
    rdsi_block_stream_t *base = &bz->base;
    base->block_comp_start = base->next_comp_block;
    bz->block_bit_start    = bz->next_bit_offset;
    base->block_raw_start  = base->next_raw_block;
    base->next_comp_block  = next_comp_byte;
    bz->next_bit_offset    = next_bit;
    base->next_raw_block   = base->block_raw_start + nbytes;
    base->block_nbytes     = nbytes;

    if (base->indexing && base->seek_table != NULL) {
        rdsi_bz2_point_t pt = {
            .hdr = {
                .raw_offset  = base->block_raw_start,
                .comp_offset = base->block_comp_start
            },
            .bits = bz->block_bit_start
        };
        RDSI_RET_ON_ERR(append_seek_row(base->seek_table, &pt, sizeof(pt)));
    }
    return RDSI_SUCCESS;
}

#define BZ2_BLOCK_MAGIC 0x314159265359ULL
#define BZ2_EOS_MAGIC   0x177245385090ULL
#define BZ2_MAGIC_MASK  0xFFFFFFFFFFFFULL

typedef struct {
    uint8_t *buf;
    offset   nbytes;
    offset   max_nbytes;
    uint8_t  acc;
    uint8_t  nbits;
} bz2_bitbuf_t;

static rdsi_return_t bz2_read_bit(bz2_stream_t *bz, uint8_t *cur_bit, uint8_t *bit_out) {
    if (bz->in_pos >= bz->in_nbytes) {
        size_t got = fread(bz->inbuf, 1, BZ2_INBUF_SIZE, bz->base.fp);
        if (got == 0) return RDSI_READ_ERR;
        bz->in_pos = 0;
        bz->in_nbytes = (offset)got;
    }
    *bit_out = (bz->inbuf[bz->in_pos] >> (7u - *cur_bit)) & 1u;
    *cur_bit += 1u;
    if (*cur_bit == 8u) {
        *cur_bit = 0;
        bz->in_pos++;
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t bz2_bitbuf_put(bz2_bitbuf_t *bb, uint64_t val, int nbits) {
    for (int i = nbits - 1; i >= 0; i--) {
        bb->acc = (uint8_t)((bb->acc << 1) | ((val >> i) & 1u));
        bb->nbits++;
        if (bb->nbits == 8u) {
            if (bb->nbytes >= bb->max_nbytes) {
                rdsi_return_t err = RDSI_SUCCESS;
                RDSI_MAYBE_GROW_RAW(bb->buf, bb->nbytes, bb->max_nbytes, 1, 65536, err);
                RDSI_RET_ON_ERR(err);
            }

            bb->buf[bb->nbytes] = bb->acc;
            bb->nbytes++;
            bb->acc = 0;
            bb->nbits = 0;
        }
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t bz2_read_magic(bz2_stream_t *bz, uint8_t *cur_bit, uint64_t *magic_out) {
    uint64_t win = 0;
    for (int i = 0; i < 48; i++) {
        uint8_t b = 0;
        RDSI_RET_ON_ERR(bz2_read_bit(bz, cur_bit, &b));
        win = (win << 1) | b;
    }
    *magic_out = win & BZ2_MAGIC_MASK;
    return RDSI_SUCCESS;
}

// Called after BZ2_EOS_MAGIC has been read; checks for a concatenated BZh[1-9] member.
static rdsi_return_t bz2_try_next_member(bz2_stream_t *bz, uint8_t *cur_bit) {
    rdsi_block_stream_t *base = &bz->base;
    uint64_t end_bit = (base->next_comp_block * 8u) + bz->next_bit_offset + 48u + 32u;
    offset next_member_byte = (end_bit + 7u) / 8u;
    if (RDSI_FSEEK(base->fp, (int64_t)next_member_byte, SEEK_SET) != 0) {
        return RDSI_READ_ERR;
    }
    bz->in_pos = 0;
    bz->in_nbytes = 0;

    int new_level = read_bz2_magic(base->fp);
    if (new_level < 0) return RDSI_READ_ERR;
    offset needed = (offset)new_level * 100000u;
    if (needed > base->max_outbuf_nbytes) {
        rdsi_return_t err = RDSI_SUCCESS;
        RDSI_MAYBE_GROW_RAW(base->outbuf, 0, base->max_outbuf_nbytes, needed,
                            4u * 1024u * 1024u, err);
        RDSI_RET_ON_ERR(err);
    }
    bz->level = (uint8_t)new_level;
    base->next_comp_block = next_member_byte + 4u;
    bz->next_bit_offset = 0;
    *cur_bit = 0;
    return RDSI_SUCCESS;
}

// Collect one bit-aligned bzip2 block into syn as a self-contained 1-block .bz2 stream.
static rdsi_return_t bz2_collect_block(bz2_stream_t *bz, uint8_t *cur_bit,
                                       bz2_bitbuf_t *syn, uint64_t *block_bits_out) {
    RDSI_RET_ON_ERR(bz2_bitbuf_put(syn, 'B', 8));
    RDSI_RET_ON_ERR(bz2_bitbuf_put(syn, 'Z', 8));
    RDSI_RET_ON_ERR(bz2_bitbuf_put(syn, 'h', 8));
    RDSI_RET_ON_ERR(bz2_bitbuf_put(syn, (uint64_t)('0' + bz->level), 8));
    RDSI_RET_ON_ERR(bz2_bitbuf_put(syn, BZ2_BLOCK_MAGIC, 48));

    // Scan payload bits with a 48-bit lookahead window until the next block or EOS magic.
    uint64_t payload_bits = 0;
    uint64_t win = 0;
    while (payload_bits < 48u || (win != BZ2_BLOCK_MAGIC && win != BZ2_EOS_MAGIC)) {
        uint8_t b = 0;
        RDSI_RET_ON_ERR(bz2_read_bit(bz, cur_bit, &b));
        if (payload_bits >= 48u) {
            RDSI_RET_ON_ERR(bz2_bitbuf_put(syn, (win >> 47) & 1u, 1));
        }
        win = ((win << 1) | b) & BZ2_MAGIC_MASK;
        payload_bits++;
    }
    if (syn->nbytes < 14u) return RDSI_FORMAT_ERR;

    // For a 1-block bzip2 stream, combinedCRC == blockCRC (bytes 10..13 of syn).
    uint32_t block_crc = decode_u32_be(syn->buf + 10);
    RDSI_RET_ON_ERR(bz2_bitbuf_put(syn, BZ2_EOS_MAGIC, 48));
    RDSI_RET_ON_ERR(bz2_bitbuf_put(syn, block_crc, 32));
    if (syn->nbits > 0) {
        RDSI_RET_ON_ERR(bz2_bitbuf_put(syn, 0, 8 - syn->nbits));
    }

    *block_bits_out = payload_bits; // 48 (leading magic) + (payload_bits - 48)
    return RDSI_SUCCESS;
}

static rdsi_return_t bz2_inflate_syn_block(bz2_stream_t *bz,
                                           const uint8_t *synbuf,
                                           offset syn_nbytes,
                                           offset *nbytes_out) {
    if (syn_nbytes > (offset)UINT_MAX) {
        return RDSI_FORMAT_ERR;
    }
    bz_stream strm = {0};
    if (BZ2_bzDecompressInit(&strm, 0, 0) != BZ_OK) return RDSI_READ_ERR;
    strm.next_in  = (char *)synbuf;
    strm.avail_in = (unsigned int)syn_nbytes;

    offset produced = 0;
    int bzret = BZ_OK;
    while (bzret == BZ_OK) {
        if (produced >= bz->base.max_outbuf_nbytes) {
            rdsi_return_t err = RDSI_SUCCESS;
            offset grow_req = (offset)bz->level * 100000u;
            RDSI_MAYBE_GROW_RAW(bz->base.outbuf, produced, bz->base.max_outbuf_nbytes,
                                grow_req, 4u * 1024u * 1024u, err);
            if (err != RDSI_SUCCESS) {
                BZ2_bzDecompressEnd(&strm);
                return err;
            }
        }
        offset avail = bz->base.max_outbuf_nbytes - produced;
        unsigned int chunk = (avail > (offset)UINT_MAX) ? UINT_MAX : (unsigned int)avail;
        strm.next_out  = (char *)(bz->base.outbuf + produced);
        strm.avail_out = chunk;

        bzret = BZ2_bzDecompress(&strm);
        produced += (offset)(chunk - strm.avail_out);
        if (bzret == BZ_OK && strm.avail_out > 0 && strm.avail_in == 0) {
            // Synthetic stream ended without reaching BZ_STREAM_END
            break;
        }
    }
    BZ2_bzDecompressEnd(&strm);
    if (bzret != BZ_STREAM_END) return RDSI_READ_ERR;
    *nbytes_out = produced;
    return RDSI_SUCCESS;
}

static rdsi_return_t bz2_load_next_block(rdsi_block_stream_t *base) {
    bz2_stream_t *bz = (bz2_stream_t *)base;
    uint8_t cur_bit = bz->next_bit_offset;

    uint64_t magic = 0;
    RDSI_RET_ON_ERR(bz2_read_magic(bz, &cur_bit, &magic));
    while (magic == BZ2_EOS_MAGIC) {
        RDSI_RET_ON_ERR(bz2_try_next_member(bz, &cur_bit));
        RDSI_RET_ON_ERR(bz2_read_magic(bz, &cur_bit, &magic));
    }
    if (magic != BZ2_BLOCK_MAGIC) return RDSI_FORMAT_ERR;

    bz2_bitbuf_t syn = {
        .buf        = bz->synbuf,
        .nbytes     = 0,
        .max_nbytes = bz->max_synbuf_nbytes,
        .acc        = 0,
        .nbits      = 0
    };
    uint64_t block_bits = 0;
    rdsi_return_t rc = bz2_collect_block(bz, &cur_bit, &syn, &block_bits);
    // Persist grown synbuf back to bz even on error so close_bz2() frees it cleanly
    bz->synbuf            = syn.buf;
    bz->max_synbuf_nbytes = syn.max_nbytes;
    RDSI_RET_ON_ERR(rc);

    offset nbytes = 0;
    RDSI_RET_ON_ERR(bz2_inflate_syn_block(bz, syn.buf, syn.nbytes, &nbytes));

    uint64_t next_abs_bit = (base->next_comp_block * 8u) + bz->next_bit_offset + block_bits;
    offset next_comp_byte = next_abs_bit / 8u;
    uint8_t next_bit      = (uint8_t)(next_abs_bit % 8u);
    if (RDSI_FSEEK(base->fp, (int64_t)next_comp_byte, SEEK_SET) != 0) {
        return RDSI_READ_ERR;
    }
    bz->in_pos = 0;
    bz->in_nbytes = 0;

    return bz2_record_block_state(bz, next_comp_byte, next_bit, nbytes);
}

void bz2_init_block_stream(bz2_stream_t *bstream, FILE *fp, uint8_t level) {
    bstream->base.fp              = fp;
    bstream->base.outbuf          = NULL;
    bstream->base.indexing        = false;
    bstream->base.next_comp_block = 4; // right past 4-byte "BZh<level>" header
    bstream->base.load_next_block = &bz2_load_next_block;
    bstream->base.skip_block      = NULL;
    bstream->base.seek_comp_pos   = &bz2_seek_comp_pos;
    bstream->level                = level;
    bstream->next_bit_offset      = 0;
    bstream->synbuf               = NULL;
    bstream->max_synbuf_nbytes    = 0;
    bstream->in_pos               = 0;
    bstream->in_nbytes            = 0;
}

/* =========================================================================
 * Streaming BGZF Writer
 * ========================================================================= */

#define BGZF_HDR_NBYTES     18u
#define BGZF_TRAILER_NBYTES  8u
#define BGZF_EOF_NBYTES     28u

static inline void put_u16_le(uint8_t dst[2], uint16_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void put_u32_le(uint8_t dst[4], uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static rdsi_return_t bgzf_compress_payload(z_stream *zstrm,
                                          const uint8_t *src,
                                          uint32_t src_nbytes,
                                          uint8_t *dst,
                                          uint32_t dst_cap,
                                          uint32_t *comp_nbytes_out) {
    if (deflateReset(zstrm) != Z_OK)
        return RDSI_WRITE_ERR;
    zstrm->next_in   = (Bytef *)src;
    zstrm->avail_in  = (uInt)src_nbytes;
    zstrm->next_out  = (Bytef *)dst;
    zstrm->avail_out = (uInt)dst_cap;

    int rc = deflate(zstrm, Z_FINISH);
    if (rc != Z_STREAM_END)
        return RDSI_WRITE_ERR;

    *comp_nbytes_out = dst_cap - (uint32_t)zstrm->avail_out;
    return RDSI_SUCCESS;
}

static uint32_t bgzf_frame_block(uint8_t *block_buf,
                                 const uint8_t *raw_in,
                                 uint32_t raw_nbytes,
                                 uint32_t comp_nbytes) {
    static const uint8_t bgzf_hdr_fixed[16] = {
        0x1f, 0x8b,             /* gzip magic */
        0x08,                   /* deflate */
        0x04,                   /* FEXTRA */
        0x00, 0x00, 0x00, 0x00, /* MTIME = 0 */
        0x00,                   /* XFL = 0 */
        0xff,                   /* OS = unknown */
        0x06, 0x00,             /* XLEN = 6 */
        0x42, 0x43,             /* SI1 = 'B', SI2 = 'C' */
        0x02, 0x00              /* SLEN = 2 */
    };
    uint32_t total_nbytes = BGZF_HDR_NBYTES + comp_nbytes + BGZF_TRAILER_NBYTES;
    memcpy(block_buf, bgzf_hdr_fixed, sizeof(bgzf_hdr_fixed));
    put_u16_le(block_buf + 16u, (uint16_t)(total_nbytes - 1u));

    uint32_t crc = (uint32_t)crc32(0L, raw_in, (uInt)raw_nbytes);
    uint8_t *trailer = block_buf + BGZF_HDR_NBYTES + comp_nbytes;
    put_u32_le(trailer, crc);
    put_u32_le(trailer + 4u, raw_nbytes);
    return total_nbytes;
}

static rdsi_return_t bgzf_emit_block(bgzf_writer_t *w,
                                     const uint8_t *raw_in,
                                     uint32_t raw_nbytes) {
    uint32_t max_comp = BGZF_BLOCK_SIZE - BGZF_HDR_NBYTES - BGZF_TRAILER_NBYTES;
    uint32_t comp_nbytes = 0;
    RDSI_RET_ON_ERR(bgzf_compress_payload(&w->zstrm, raw_in, raw_nbytes,
                                         w->outbuf + BGZF_HDR_NBYTES,
                                         max_comp, &comp_nbytes));
    uint32_t block_nbytes =
        bgzf_frame_block(w->outbuf, raw_in, raw_nbytes, comp_nbytes);
    if (fwrite(w->outbuf, 1, block_nbytes, w->fp) != block_nbytes)
        return RDSI_WRITE_ERR;
    return RDSI_SUCCESS;
}

rdsi_return_t bgzf_writer_init(bgzf_writer_t *w, FILE *fp, int level) {
    if (!w || !fp)
        return RDSI_FORMAT_ERR;
    if (level != Z_DEFAULT_COMPRESSION && (level < 0 || level > 9))
        return RDSI_FORMAT_ERR;

    memset(w, 0, sizeof(*w));
    w->fp = fp;
    w->level = level;
    if (deflateInit2(&w->zstrm, level, Z_DEFLATED, -15, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
        return RDSI_MEM_ERR;
    }
    w->zstrm_init = true;
    return RDSI_SUCCESS;
}

rdsi_return_t bgzf_writer_write(bgzf_writer_t *w, const void *buf, size_t nbytes) {
    if (!w || !w->zstrm_init || !w->fp || (!buf && nbytes > 0))
        return RDSI_FORMAT_ERR;

    const uint8_t *src = (const uint8_t *)buf;
    size_t left = nbytes;
    while (left > 0) {
        size_t avail = (size_t)(BGZF_MAX_IN_NBYTES - w->in_nbytes);
        size_t ncopy = (left < avail) ? left : avail;
        memcpy(w->inbuf + w->in_nbytes, src, ncopy);
        w->in_nbytes += (offset)ncopy;
        src += ncopy;
        left -= ncopy;
        if (w->in_nbytes == BGZF_MAX_IN_NBYTES) {
            RDSI_RET_ON_ERR(bgzf_emit_block(w, w->inbuf, BGZF_MAX_IN_NBYTES));
            w->in_nbytes = 0;
        }
    }
    return RDSI_SUCCESS;
}

rdsi_return_t bgzf_writer_finish(bgzf_writer_t *w) {
    static const uint8_t eof_block[BGZF_EOF_NBYTES] = {
        0x1f, 0x8b, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff,
        0x06, 0x00, 0x42, 0x43, 0x02, 0x00, 0x1b, 0x00,
        0x03, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    if (!w || !w->zstrm_init || !w->fp)
        return RDSI_FORMAT_ERR;

    if (w->in_nbytes > 0) {
        RDSI_RET_ON_ERR(bgzf_emit_block(w, w->inbuf, (uint32_t)w->in_nbytes));
        w->in_nbytes = 0;
    }
    if (fwrite(eof_block, 1, sizeof(eof_block), w->fp) != sizeof(eof_block))
        return RDSI_WRITE_ERR;
    return RDSI_SUCCESS;
}

void bgzf_writer_destroy(bgzf_writer_t *w) {
    if (!w)
        return;
    if (w->zstrm_init) {
        deflateEnd(&w->zstrm);
        w->zstrm_init = false;
    }
    w->fp = NULL;
    w->in_nbytes = 0;
}

/* =========================================================================
 * Streaming XZ (liblzma) Block Codec
 * ========================================================================= */

static rdsi_return_t xz_fill_inbuf(xz_stream_t *xz) {
    if (xz->in_pos < xz->in_nbytes)
        return RDSI_SUCCESS;
    size_t nread = fread(xz->inbuf, 1, sizeof(xz->inbuf), xz->base.fp);
    xz->fp_offset += (offset)nread;
    xz->in_pos = 0;
    xz->in_nbytes = (offset)nread;
    return (nread > 0) ? RDSI_SUCCESS : RDSI_READ_ERR;
}

static rdsi_return_t xz_read_bytes(xz_stream_t *xz, uint8_t *dst, size_t want) {
    size_t got = 0;
    while (got < want) {
        RDSI_RET_ON_ERR(xz_fill_inbuf(xz));
        size_t avail = (size_t)(xz->in_nbytes - xz->in_pos);
        size_t step = (want - got < avail) ? (want - got) : avail;
        memcpy(dst + got, xz->inbuf + xz->in_pos, step);
        xz->in_pos += (offset)step;
        got += step;
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t xz_step_code(xz_stream_t *xz, lzma_stream *strm,
                                  lzma_ret *lret_out) {
    RDSI_RET_ON_ERR(xz_fill_inbuf(xz));
    strm->next_in = xz->inbuf + xz->in_pos;
    strm->avail_in = (size_t)(xz->in_nbytes - xz->in_pos);
    *lret_out = lzma_code(strm, LZMA_RUN);
    xz->in_pos = xz->in_nbytes - (offset)strm->avail_in;
    return RDSI_SUCCESS;
}

static offset xz_stream_comp_pos(const xz_stream_t *xz) {
    return xz->fp_offset - (xz->in_nbytes - xz->in_pos);
}

static rdsi_return_t xz_consume_index_and_footer(xz_stream_t *xz,
                                                 uint8_t index_indicator) {
    lzma_stream idx_strm = LZMA_STREAM_INIT;
    lzma_index *parsed = NULL;
    if (lzma_index_decoder(&idx_strm, &parsed, UINT64_MAX) != LZMA_OK)
        return RDSI_MEM_ERR;

    idx_strm.next_in = &index_indicator;
    idx_strm.avail_in = 1;
    lzma_ret lret = lzma_code(&idx_strm, LZMA_RUN);
    while (lret == LZMA_OK) {
        if (xz_step_code(xz, &idx_strm, &lret) != RDSI_SUCCESS) {
            lzma_end(&idx_strm);
            lzma_index_end(parsed, NULL);
            return RDSI_READ_ERR;
        }
    }
    lzma_end(&idx_strm);
    lzma_index_end(parsed, NULL);
    if (lret != LZMA_STREAM_END)
        return RDSI_FORMAT_ERR;

    uint8_t footer[LZMA_STREAM_HEADER_SIZE];
    RDSI_RET_ON_ERR(xz_read_bytes(xz, footer, sizeof(footer)));
    lzma_stream_flags fflags;
    if (lzma_stream_footer_decode(&fflags, footer) != LZMA_OK)
        return RDSI_FORMAT_ERR;

    xz->need_stream_hdr = true;
    return RDSI_SUCCESS;
}

static rdsi_return_t xz_decode_stream_header(xz_stream_t *xz) {
    /* Concatenated .xz streams may be separated by 4-byte NUL padding */
    uint8_t prefix[4];
    RDSI_RET_ON_ERR(xz_read_bytes(xz, prefix, 4));
    while (prefix[0] == 0 && prefix[1] == 0 && prefix[2] == 0 && prefix[3] == 0) {
        RDSI_RET_ON_ERR(xz_read_bytes(xz, prefix, 4));
    }

    uint8_t hdr[LZMA_STREAM_HEADER_SIZE];
    memcpy(hdr, prefix, 4);
    RDSI_RET_ON_ERR(xz_read_bytes(xz, hdr + 4, LZMA_STREAM_HEADER_SIZE - 4));

    lzma_stream_flags sflags;
    if (lzma_stream_header_decode(&sflags, hdr) != LZMA_OK)
        return RDSI_FORMAT_ERR;

    xz->check = sflags.check;
    xz->need_stream_hdr = false;
    return RDSI_SUCCESS;
}

static rdsi_return_t xz_open_next_block(xz_stream_t *xz) {
    while (1) {
        if (xz->need_stream_hdr) {
            RDSI_RET_ON_ERR(xz_decode_stream_header(xz));
        }

        offset block_off = xz_stream_comp_pos(xz);
        uint8_t hdr_size_byte = 0;
        RDSI_RET_ON_ERR(xz_read_bytes(xz, &hdr_size_byte, 1));
        if (hdr_size_byte == 0x00) {
            RDSI_RET_ON_ERR(xz_consume_index_and_footer(xz, hdr_size_byte));
            continue;
        }

        uint32_t hdr_nbytes = lzma_block_header_size_decode(hdr_size_byte);
        if (hdr_nbytes < LZMA_BLOCK_HEADER_SIZE_MIN ||
            hdr_nbytes > LZMA_BLOCK_HEADER_SIZE_MAX) {
            return RDSI_FORMAT_ERR;
        }

        uint8_t hdr_buf[LZMA_BLOCK_HEADER_SIZE_MAX];
        hdr_buf[0] = hdr_size_byte;
        RDSI_RET_ON_ERR(xz_read_bytes(xz, hdr_buf + 1, hdr_nbytes - 1u));

        lzma_filter filters[LZMA_FILTERS_MAX + 1];
        memset(filters, 0, sizeof(filters));
        memset(&xz->block, 0, sizeof(xz->block));
        xz->block.version = 0;
        xz->block.check = xz->check;
        xz->block.filters = filters;
        xz->block.header_size = hdr_nbytes;

        if (lzma_block_header_decode(&xz->block, NULL, hdr_buf) != LZMA_OK)
            return RDSI_FORMAT_ERR;

        lzma_ret lret = lzma_block_decoder(&xz->strm, &xz->block);
        for (size_t i = 0; filters[i].id != LZMA_VLI_UNKNOWN; i++) {
            free(filters[i].options);
        }
        xz->block.filters = NULL;
        if (lret != LZMA_OK)
            return RDSI_READ_ERR;

        xz->base.block_comp_start = block_off;
        xz->in_block = true;

        if (xz->base.indexing && xz->base.seek_table != NULL) {
            rdsi_xz_point_t pt = {
                .hdr = {
                    .raw_offset  = xz->base.next_raw_block,
                    .comp_offset = block_off
                },
                .check = (uint8_t)xz->check
            };
            RDSI_RET_ON_ERR(append_seek_row(xz->base.seek_table, &pt, sizeof(pt)));
        }
        return RDSI_SUCCESS;
    }
}

static rdsi_return_t xz_seek_comp_pos(rdsi_block_stream_t *base,
                                      const rdsi_seek_header_t *hdr) {
    xz_stream_t *xz = (xz_stream_t *)base;
    const rdsi_xz_point_t *pt = (const rdsi_xz_point_t *)hdr;
    if (RDSI_FSEEK(base->fp, (int64_t)hdr->comp_offset, SEEK_SET) != 0)
        return RDSI_READ_ERR;
    xz->fp_offset = hdr->comp_offset;
    xz->check = (lzma_check)pt->check;
    xz->in_pos = 0;
    xz->in_nbytes = 0;
    xz->in_block = false;
    xz->need_stream_hdr = false;
    return RDSI_SUCCESS;
}

static rdsi_return_t xz_load_next_block(rdsi_block_stream_t *base) {
    xz_stream_t *xz = (xz_stream_t *)base;
    if (XZ_OUTBUF_SIZE > base->max_outbuf_nbytes) {
        rdsi_return_t err = RDSI_SUCCESS;
        RDSI_MAYBE_GROW_RAW(base->outbuf, 0, base->max_outbuf_nbytes,
                            XZ_OUTBUF_SIZE, XZ_OUTBUF_SIZE, err);
        RDSI_RET_ON_ERR(err);
    }
    offset produced = 0;

    while (produced == 0) {
        if (!xz->in_block) {
            RDSI_RET_ON_ERR(xz_open_next_block(xz));
        }

        xz->strm.next_out = base->outbuf;
        xz->strm.avail_out = XZ_OUTBUF_SIZE;
        while (xz->strm.avail_out > 0 && xz->in_block) {
            lzma_ret lret = LZMA_OK;
            RDSI_RET_ON_ERR(xz_step_code(xz, &xz->strm, &lret));
            if (lret == LZMA_STREAM_END) {
                xz->in_block = false;
            } else if (lret != LZMA_OK) {
                return RDSI_READ_ERR;
            }
        }
        produced = (offset)(XZ_OUTBUF_SIZE - xz->strm.avail_out);
    }

    base->block_raw_start = base->next_raw_block;
    base->next_raw_block  = base->block_raw_start + produced;
    base->block_nbytes    = produced;
    return RDSI_SUCCESS;
}

static lzma_index *xz_parse_one_stream(FILE *fp, offset end_pos, offset padding,
                                       offset *stream_nbytes_out) {
    if (end_pos < (offset)(2u * LZMA_STREAM_HEADER_SIZE))
        return NULL;

    uint8_t hdr_buf[LZMA_STREAM_HEADER_SIZE];
    lzma_stream_flags fflags, hflags;
    if (RDSI_FSEEK(fp, (int64_t)(end_pos - LZMA_STREAM_HEADER_SIZE), SEEK_SET) != 0 ||
        fread(hdr_buf, 1, sizeof(hdr_buf), fp) != sizeof(hdr_buf) ||
        lzma_stream_footer_decode(&fflags, hdr_buf) != LZMA_OK ||
        fflags.backward_size > end_pos - (offset)(2u * LZMA_STREAM_HEADER_SIZE)) {
        return NULL;
    }

    offset idx_off = end_pos - LZMA_STREAM_HEADER_SIZE - fflags.backward_size;
    if (RDSI_FSEEK(fp, (int64_t)idx_off, SEEK_SET) != 0)
        return NULL;

    lzma_stream strm = LZMA_STREAM_INIT;
    lzma_index *idx = NULL;
    if (lzma_index_decoder(&strm, &idx, UINT64_MAX) != LZMA_OK)
        return NULL;

    uint8_t buf[4096];
    offset left = fflags.backward_size;
    lzma_ret lret = LZMA_OK;
    while (lret == LZMA_OK && left > 0) {
        size_t want = (left < sizeof(buf)) ? (size_t)left : sizeof(buf);
        if (fread(buf, 1, want, fp) != want) {
            lret = LZMA_DATA_ERROR;
            break;
        }
        left -= (offset)want;
        strm.next_in = buf;
        strm.avail_in = want;
        lret = lzma_code(&strm, LZMA_RUN);
    }
    lzma_end(&strm);

    offset stream_nbytes = (lret == LZMA_STREAM_END && left == 0)
                               ? (offset)lzma_index_stream_size(idx)
                               : 0;
    if (stream_nbytes == 0 || stream_nbytes > end_pos ||
        RDSI_FSEEK(fp, (int64_t)(end_pos - stream_nbytes), SEEK_SET) != 0 ||
        fread(hdr_buf, 1, sizeof(hdr_buf), fp) != sizeof(hdr_buf) ||
        lzma_stream_header_decode(&hflags, hdr_buf) != LZMA_OK ||
        lzma_stream_flags_compare(&hflags, &fflags) != LZMA_OK ||
        lzma_index_stream_flags(idx, &fflags) != LZMA_OK ||
        lzma_index_stream_padding(idx, padding) != LZMA_OK) {
        lzma_index_end(idx, NULL);
        return NULL;
    }

    *stream_nbytes_out = stream_nbytes;
    return idx;
}

static lzma_index *xz_parse_file_index(FILE *fp) {
    if (RDSI_FSEEK(fp, 0, SEEK_END) != 0)
        return NULL;
    int64_t fsz = RDSI_FTELL(fp);
    if (fsz < (int64_t)(2u * LZMA_STREAM_HEADER_SIZE))
        return NULL;

    offset pos = (offset)fsz;
    lzma_index *combined = NULL;
    while (pos > 0) {
        offset padding = 0;
        while (pos >= 4u) {
            uint8_t pad[4];
            if (RDSI_FSEEK(fp, (int64_t)(pos - 4u), SEEK_SET) != 0 ||
                fread(pad, 1, 4, fp) != 4) {
                lzma_index_end(combined, NULL);
                return NULL;
            }
            if (pad[0] || pad[1] || pad[2] || pad[3])
                break;
            pos -= 4u;
            padding += 4u;
        }
        if (pos == 0)
            break;

        offset stream_nbytes = 0;
        lzma_index *one = xz_parse_one_stream(fp, pos, padding, &stream_nbytes);
        if (!one || (combined && lzma_index_cat(one, combined, NULL) != LZMA_OK)) {
            lzma_index_end(one, NULL);
            lzma_index_end(combined, NULL);
            return NULL;
        }
        combined = one;
        pos -= stream_nbytes;
    }
    return combined;
}

static rdsi_return_t xz_skip_block(rdsi_block_stream_t *base) {
    xz_stream_t *xz = (xz_stream_t *)base;
    if (!xz->index_probed) {
        xz->index_probed = true;
        int64_t saved = RDSI_FTELL(base->fp);
        if (saved >= 0) {
            xz->file_index = xz_parse_file_index(base->fp);
            if (RDSI_FSEEK(base->fp, saved, SEEK_SET) != 0) {
                lzma_index_end(xz->file_index, NULL);
                xz->file_index = NULL;
                return RDSI_READ_ERR;
            }
        }
    }
    if (!xz->file_index || lzma_index_block_count(xz->file_index) <= 1u) {
        return xz_load_next_block(base);
    }

    lzma_index_iter iter;
    lzma_index_iter_init(&iter, xz->file_index);
    if (lzma_index_iter_locate(&iter, base->next_raw_block)) {
        return RDSI_READ_ERR;
    }

    offset raw_off   = (offset)iter.block.uncompressed_file_offset;
    offset comp_off  = (offset)iter.block.compressed_file_offset;
    offset raw_len   = (offset)iter.block.uncompressed_size;
    offset comp_end  = comp_off + (offset)iter.block.total_size;
    uint8_t check    = (uint8_t)iter.stream.flags->check;

    if (!(xz->in_block && base->next_raw_block > raw_off)) {
        if (raw_off != base->next_raw_block) {
            return xz_load_next_block(base);
        }
        if (base->indexing && base->seek_table != NULL) {
            rdsi_xz_point_t pt = { .hdr = { raw_off, comp_off }, .check = check };
            RDSI_RET_ON_ERR(append_seek_row(base->seek_table, &pt, sizeof(pt)));
        }
    }

    bool has_next = !lzma_index_iter_next(&iter, LZMA_INDEX_ITER_BLOCK);
    offset next_comp = has_next ? (offset)iter.block.compressed_file_offset : comp_end;
    if (RDSI_FSEEK(base->fp, (int64_t)next_comp, SEEK_SET) != 0)
        return RDSI_READ_ERR;

    xz->fp_offset       = next_comp;
    xz->in_pos          = 0;
    xz->in_nbytes       = 0;
    xz->in_block        = false;
    xz->need_stream_hdr = false;
    if (has_next) {
        xz->check = iter.stream.flags->check;
    }

    base->block_comp_start = comp_off;
    base->block_raw_start  = raw_off;
    base->next_raw_block   = raw_off + raw_len;
    base->block_nbytes     = 0;
    return RDSI_SUCCESS;
}

void xz_init_block_stream(xz_stream_t *xstream, FILE *fp) {
    xstream->base.fp              = fp;
    xstream->base.outbuf          = NULL;
    xstream->base.indexing        = false;
    xstream->base.load_next_block = &xz_load_next_block;
    xstream->base.skip_block      = &xz_skip_block;
    xstream->base.seek_comp_pos   = &xz_seek_comp_pos;
    xstream->strm                 = (lzma_stream)LZMA_STREAM_INIT;
    memset(&xstream->block, 0, sizeof(xstream->block));
    xstream->check                = LZMA_CHECK_NONE;
    xstream->in_block             = false;
    xstream->need_stream_hdr      = true;
    xstream->fp_offset            = 0;
    xstream->file_index           = NULL;
    xstream->index_probed         = false;
    xstream->in_pos               = 0;
    xstream->in_nbytes            = 0;
}

void xz_free_stream(xz_stream_t *xstream) {
    if (!xstream)
        return;
    lzma_index_end(xstream->file_index, NULL);
    xstream->file_index = NULL;
    lzma_end(&xstream->strm);
}

/* =========================================================================
 * Streaming Multi-Block XZ Writer (R-free core)
 * ========================================================================= */

static rdsi_return_t xz_writer_drain(xz_writer_t *w, const uint8_t *src,
                                     size_t nbytes, lzma_action action) {
    w->strm.next_in = src;
    w->strm.avail_in = nbytes;

    while (1) {
        w->strm.next_out = w->outbuf;
        w->strm.avail_out = sizeof(w->outbuf);
        lzma_ret lret = lzma_code(&w->strm, action);
        size_t produced = sizeof(w->outbuf) - w->strm.avail_out;
        if (produced > 0) {
            if (fwrite(w->outbuf, 1, produced, w->fp) != produced)
                return RDSI_WRITE_ERR;
        }
        if (action == LZMA_RUN) {
            if (lret != LZMA_OK)
                return RDSI_WRITE_ERR;
            if (w->strm.avail_in == 0 && w->strm.avail_out > 0)
                return RDSI_SUCCESS;
        } else {
            if (lret == LZMA_STREAM_END)
                return RDSI_SUCCESS;
            if (lret != LZMA_OK)
                return RDSI_WRITE_ERR;
        }
    }
}

rdsi_return_t xz_writer_init(xz_writer_t *w, FILE *fp, uint32_t preset,
                             offset block_nbytes) {
    if (!w || !fp || preset > 9u)
        return RDSI_FORMAT_ERR;
    memset(w, 0, sizeof(*w));
    w->fp = fp;
    w->strm = (lzma_stream)LZMA_STREAM_INIT;
    w->block_nbytes = (block_nbytes > 0) ? block_nbytes : (offset)XZ_DEFAULT_BLOCK_NBYTES;
    if (lzma_easy_encoder(&w->strm, preset, LZMA_CHECK_CRC32) != LZMA_OK)
        return RDSI_MEM_ERR;
    w->strm_init = true;
    return RDSI_SUCCESS;
}

rdsi_return_t xz_writer_write(xz_writer_t *w, const void *buf, size_t nbytes) {
    if (!w || !w->strm_init || !w->fp || (!buf && nbytes > 0))
        return RDSI_FORMAT_ERR;

    const uint8_t *src = (const uint8_t *)buf;
    size_t left = nbytes;
    while (left > 0) {
        offset room = w->block_nbytes - w->in_block_nbytes;
        size_t take = ((offset)left < room) ? left : (size_t)room;
        RDSI_RET_ON_ERR(xz_writer_drain(w, src, take, LZMA_RUN));
        w->in_block_nbytes += (offset)take;
        src += take;
        left -= take;
        if (w->in_block_nbytes == w->block_nbytes) {
            RDSI_RET_ON_ERR(xz_writer_drain(w, NULL, 0, LZMA_FULL_FLUSH));
            w->in_block_nbytes = 0;
        }
    }
    return RDSI_SUCCESS;
}

rdsi_return_t xz_writer_finish(xz_writer_t *w) {
    if (!w || !w->strm_init || !w->fp)
        return RDSI_FORMAT_ERR;
    return xz_writer_drain(w, NULL, 0, LZMA_FINISH);
}

void xz_writer_destroy(xz_writer_t *w) {
    if (!w)
        return;
    if (w->strm_init) {
        lzma_end(&w->strm);
        w->strm_init = false;
    }
    w->fp = NULL;
    w->in_block_nbytes = 0;
}

/* =========================================================================
 * Lossless Streaming Recompression (any RDS/RData -> BGZF or multi-block XZ)
 * ========================================================================= */

typedef rdsi_return_t (*recomp_write_fn)(void *writer, const void *buf, size_t nbytes);

static rdsi_return_t recomp_pump_raw(FILE *in_fp, void *writer, recomp_write_fn write_fn) {
    uint8_t buf[65536];
    while (1) {
        size_t got = fread(buf, 1, sizeof(buf), in_fp);
        if (got > 0) {
            RDSI_RET_ON_ERR(write_fn(writer, buf, got));
        }
        if (got < sizeof(buf)) {
            return ferror(in_fp) ? RDSI_READ_ERR : RDSI_SUCCESS;
        }
    }
}

static rdsi_return_t recomp_pump_gz(FILE *in_fp, void *writer, recomp_write_fn write_fn) {
    z_stream strm = {0};
    if (inflateInit2(&strm, 47) != Z_OK)
        return RDSI_MEM_ERR;

    uint8_t inbuf[32768];
    uint8_t outbuf[65536];
    rdsi_return_t rc = RDSI_SUCCESS;
    bool eof_reached = false;

    while (!eof_reached) {
        if (strm.avail_in == 0) {
            size_t got = fread(inbuf, 1, sizeof(inbuf), in_fp);
            if (got == 0) {
                rc = ferror(in_fp) ? RDSI_READ_ERR : RDSI_FORMAT_ERR;
                break;
            }
            strm.next_in = inbuf;
            strm.avail_in = (uInt)got;
        }
        strm.next_out = outbuf;
        strm.avail_out = (uInt)sizeof(outbuf);
        int zret = inflate(&strm, Z_NO_FLUSH);
        size_t produced = sizeof(outbuf) - strm.avail_out;
        if (produced > 0) {
            rc = write_fn(writer, outbuf, produced);
            if (rc != RDSI_SUCCESS) break;
        }
        if (zret == Z_STREAM_END) {
            if (strm.avail_in == 0) {
                size_t peek = fread(inbuf, 1, sizeof(inbuf), in_fp);
                if (peek == 0) {
                    if (ferror(in_fp)) rc = RDSI_READ_ERR;
                    eof_reached = true;
                    break;
                }
                strm.next_in = inbuf;
                strm.avail_in = (uInt)peek;
            }
            if (inflateReset(&strm) != Z_OK) {
                rc = RDSI_READ_ERR;
                break;
            }
        } else if (zret != Z_OK) {
            rc = RDSI_FORMAT_ERR;
            break;
        }
    }
    inflateEnd(&strm);
    return rc;
}

static rdsi_return_t recomp_pump_bz2(FILE *in_fp, void *writer, recomp_write_fn write_fn) {
    bz_stream strm = {0};
    if (BZ2_bzDecompressInit(&strm, 0, 0) != BZ_OK)
        return RDSI_MEM_ERR;

    uint8_t inbuf[32768];
    uint8_t outbuf[65536];
    rdsi_return_t rc = RDSI_SUCCESS;
    bool eof_reached = false;

    while (!eof_reached) {
        if (strm.avail_in == 0) {
            size_t got = fread(inbuf, 1, sizeof(inbuf), in_fp);
            if (got == 0) {
                rc = ferror(in_fp) ? RDSI_READ_ERR : RDSI_FORMAT_ERR;
                break;
            }
            strm.next_in = (char *)inbuf;
            strm.avail_in = (unsigned int)got;
        }
        strm.next_out = (char *)outbuf;
        strm.avail_out = (unsigned int)sizeof(outbuf);
        int bret = BZ2_bzDecompress(&strm);
        size_t produced = sizeof(outbuf) - strm.avail_out;
        if (produced > 0) {
            rc = write_fn(writer, outbuf, produced);
            if (rc != RDSI_SUCCESS) break;
        }
        if (bret == BZ_STREAM_END) {
            char *rem_in = strm.next_in;
            unsigned int rem_avail = strm.avail_in;
            if (rem_avail == 0) {
                size_t peek = fread(inbuf, 1, sizeof(inbuf), in_fp);
                if (peek == 0) {
                    if (ferror(in_fp)) rc = RDSI_READ_ERR;
                    eof_reached = true;
                    break;
                }
                rem_in = (char *)inbuf;
                rem_avail = (unsigned int)peek;
            }
            BZ2_bzDecompressEnd(&strm);
            memset(&strm, 0, sizeof(strm));
            if (BZ2_bzDecompressInit(&strm, 0, 0) != BZ_OK) {
                return RDSI_MEM_ERR;
            }
            strm.next_in = rem_in;
            strm.avail_in = rem_avail;
        } else if (bret != BZ_OK) {
            rc = RDSI_FORMAT_ERR;
            break;
        }
    }
    BZ2_bzDecompressEnd(&strm);
    return rc;
}

static rdsi_return_t recomp_pump_xz(FILE *in_fp, void *writer, recomp_write_fn write_fn) {
    lzma_stream strm = LZMA_STREAM_INIT;
    if (lzma_stream_decoder(&strm, UINT64_MAX, LZMA_CONCATENATED) != LZMA_OK)
        return RDSI_MEM_ERR;

    uint8_t inbuf[32768];
    uint8_t outbuf[65536];
    lzma_action action = LZMA_RUN;
    rdsi_return_t rc = RDSI_SUCCESS;

    while (1) {
        if (strm.avail_in == 0 && action == LZMA_RUN) {
            size_t got = fread(inbuf, 1, sizeof(inbuf), in_fp);
            if (ferror(in_fp)) {
                rc = RDSI_READ_ERR;
                break;
            }
            strm.next_in = inbuf;
            strm.avail_in = got;
            if (got == 0)
                action = LZMA_FINISH;
        }
        strm.next_out = outbuf;
        strm.avail_out = sizeof(outbuf);
        lzma_ret lret = lzma_code(&strm, action);
        size_t produced = sizeof(outbuf) - strm.avail_out;
        if (produced > 0) {
            rc = write_fn(writer, outbuf, produced);
            if (rc != RDSI_SUCCESS) break;
        }
        if (lret == LZMA_STREAM_END)
            break;
        if (lret != LZMA_OK) {
            rc = RDSI_FORMAT_ERR;
            break;
        }
    }
    lzma_end(&strm);
    return rc;
}

static rdsi_return_t recomp_write_bgzf(void *w, const void *buf, size_t nbytes) {
    return bgzf_writer_write((bgzf_writer_t *)w, buf, nbytes);
}

static rdsi_return_t recomp_write_xz(void *w, const void *buf, size_t nbytes) {
    return xz_writer_write((xz_writer_t *)w, buf, nbytes);
}

rdsi_return_t rdsi_recompress_file(const char *src_path, const char *dst_path,
                                   seek_mode_t dst_mode, int level,
                                   offset block_nbytes) {
    if (!src_path || !dst_path)
        return RDSI_FORMAT_ERR;
    if (level < 0 || level > 9)
        return RDSI_FORMAT_ERR;
    if (dst_mode != raw && dst_mode != bgzf && dst_mode != xz)
        return RDSI_UNSUPPORTED_ERR;

    /* Peek source compression mode using create_rdsi_stream's auto-detection */
    rdsi_input_t *probe = create_rdsi_stream(src_path, raw, 0);
    if (!probe)
        return RDSI_READ_ERR;
    seek_mode_t src_mode = probe->mode;
    free_rdsi_input(probe);

    if (dst_mode == raw) {
        dst_mode = (src_mode == xz) ? xz : bgzf;
    }

    FILE *in_fp = fopen(src_path, "rb");
    if (!in_fp)
        return RDSI_READ_ERR;
    FILE *out_fp = fopen(dst_path, "wb");
    if (!out_fp) {
        fclose(in_fp);
        return RDSI_WRITE_ERR;
    }

    void *writer = NULL;
    recomp_write_fn write_fn = NULL;
    rdsi_return_t rc = RDSI_SUCCESS;

    if (dst_mode == bgzf) {
        bgzf_writer_t *bw = (bgzf_writer_t *)calloc(1, sizeof(bgzf_writer_t));
        if (!bw) {
            rc = RDSI_MEM_ERR;
        } else {
            rc = bgzf_writer_init(bw, out_fp, level);
            writer = bw;
            write_fn = &recomp_write_bgzf;
        }
    } else {
        xz_writer_t *xw = (xz_writer_t *)calloc(1, sizeof(xz_writer_t));
        if (!xw) {
            rc = RDSI_MEM_ERR;
        } else {
            rc = xz_writer_init(xw, out_fp, (uint32_t)level, block_nbytes);
            writer = xw;
            write_fn = &recomp_write_xz;
        }
    }

    if (rc == RDSI_SUCCESS) {
        switch (src_mode) {
            case raw:
                rc = recomp_pump_raw(in_fp, writer, write_fn);
                break;
            case zran:
            case bgzf:
                rc = recomp_pump_gz(in_fp, writer, write_fn);
                break;
            case bzip2:
                rc = recomp_pump_bz2(in_fp, writer, write_fn);
                break;
            case xz:
                rc = recomp_pump_xz(in_fp, writer, write_fn);
                break;
        }
    }

    if (rc == RDSI_SUCCESS) {
        if (dst_mode == bgzf) {
            rc = bgzf_writer_finish((bgzf_writer_t *)writer);
        } else {
            rc = xz_writer_finish((xz_writer_t *)writer);
        }
    }

    if (writer) {
        if (dst_mode == bgzf) {
            bgzf_writer_destroy((bgzf_writer_t *)writer);
        } else {
            xz_writer_destroy((xz_writer_t *)writer);
        }
        free(writer);
    }
    fclose(in_fp);
    if (fclose(out_fp) != 0 && rc == RDSI_SUCCESS)
        rc = RDSI_WRITE_ERR;
    return rc;
}
