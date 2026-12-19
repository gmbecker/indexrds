#include "indexrds.h"

static const rdsi_zran_point_t *scan_seek_table(rdsi_seek_table_t *seek, offset target);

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

// binary search by raw offset for highest checkpoint before target
static const rdsi_zran_point_t *scan_seek_table(rdsi_seek_table_t *seek, offset target) {
    if (!seek || !seek->seek_data) return NULL;
    offset low, high;
    low = 0;
    high = seek->n_seek_rows;
    if (high == 0) return NULL;
    rdsi_zran_point_t *pt;
    // binary search through available checkpoints for
    // latest one before target
    while (low + 1 < high) {
        pt = (rdsi_zran_point_t *)(seek->seek_data + ((low + high)/2) * seek->seek_row_bytes);
        if (pt->hdr.raw_offset <= target) low =  (low + high)/2;
        else high = (low + high)/2;
    }
    pt = (rdsi_zran_point_t *)(seek->seek_data + low * seek->seek_row_bytes);
    // we didn't find one
    if (pt->hdr.raw_offset > target) return NULL;
    return (const rdsi_zran_point_t *)pt;
}