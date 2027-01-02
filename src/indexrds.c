#include "indexrds.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/stat.h>

static const rdsi_elt_row_t RDSI_EMPTY_ELT_ROW = {
    .start_voffset = UINT64_MAX,
    .body_end_voffset   = UINT64_MAX,
    .attrib_end_voffset    = UINT64_MAX,
    .first_attr_elt_idx    = RDSI_NO_IDX,
    .attr_tag_ref_idx      = RDSI_NO_IDX,
    .first_names_idx       = RDSI_NO_IDX,
    .first_elt_idx         = RDSI_NO_IDX,
    .parent_idx            = RDSI_NO_IDX,
};

static const rdsi_ref_row_t RDSI_EMPTY_REF_ROW = {
    .str_pool_offset = UINT64_MAX,
    .ref_voffset     = UINT64_MAX,
    .ref_end_voffset = UINT64_MAX,
    .str_nbytes      = -1,
};

static rdsi_return_t close_zran(void *rdsi_in);
static rdsi_return_t close_bgzf(void *rdsi_in);
static rdsi_return_t close_bz2(void *rdsi_in);
static rdsi_return_t close_xz(void *rdsi_in);
static rdsi_return_t capture_file_fingerprint(rdsi_input_t *stream, rdsi_index_t *index);
static rdsi_return_t ref_event_add(rdsi_index_t *index, offset voffset, uint32_t ref_idx, uint8_t nbytes, uint8_t is_def);
static rdsi_return_t ref_row_add(rdsi_index_t *index, rdsi_ref_row_t *new_row, uint32_t *ref_idx_out);
static rdsi_return_t elt_reserve_rows(rdsi_index_t *index, uint64_t nrows, uint32_t curstart, uint32_t *start_idx_out);
static rdsi_return_t elt_row_add(rdsi_index_t *index, rdsi_elt_row_t *newrow, uint32_t idx);
static rdsi_return_t read_row_attribs(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, bool skip, bool register_names, rdsi_elt_row_t *row);
static rdsi_return_t read_attribs(rdsi_input_t *stream, rdsi_index_t *index, bool capture_names, uint32_t *name_idx_out, bool index_attrs, uint32_t parent_idx, uint32_t *first_attr_idx_out, uint32_t *n_attrs_out);
static rdsi_return_t read_rdata_root(rdsi_input_t *stream, rdsi_index_t *index, uint32_t root_idx);
static rdsi_return_t read_item(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, uint32_t parent_idx, bool skip);
static rdsi_return_t read_item_content(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, uint32_t parent_idx, bool skip, offset start_voffset, uint32_t packed_flags, rdsi_elt_row_t *row_out);
static rdsi_return_t consume_refsxp(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row);
static rdsi_return_t consume_symsxp(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row);
static rdsi_return_t consume_envsxp(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row);
static rdsi_return_t consume_instringvec(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row);
static rdsi_return_t consume_extptrsxp(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row);
static rdsi_return_t consume_pairlist_family(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row);
static rdsi_return_t consume_charsxp_or_prim(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row);
static rdsi_return_t consume_atomic_vec(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, bool skip, rdsi_elt_row_t *new_row);
static rdsi_return_t consume_container_vec(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, bool skip, rdsi_elt_row_t *new_row);
static rdsi_return_t consume_bc1( rdsi_input_t *stream, rdsi_index_t *index);
static rdsi_return_t consume_bclang( rdsi_input_t *stream, rdsi_index_t *index, int32_t type);
static rdsi_return_t consume_strsxp(rdsi_input_t *stream, rdsi_index_t *index, R_xlen_t length);
static rdsi_return_t read_raw(void *rdsi_in, void *buf, uint64_t n);
static rdsi_return_t skip_raw(void *rdsi_in, uint64_t n);
static rdsi_return_t seek_raw(void *rdsi_in, offset pos);
static offset position_raw(void *rdsi_in);
static rdsi_return_t read_i32_raw(rdsi_input_t *stream, int32_t *out, uint8_t raw_out[4]);
static rdsi_return_t read_header_rdsi(rdsi_input_t *stream, rdsi_index_t *index);




// look at first 12 bytes to determine file type
// if we don't get all 12, error
// if it's not gzipped, assume raw [0] != 0x1f || [1] != 0x8b
// if it's gzipped but not bgzf, assume zran [2] != 0x08 || !([3] & 0x04)
// otherwise, assume bgzf


static rdsi_return_t detect_seek_mode(FILE *fp, seek_mode_t *mode_out) {
    uint8_t hdr12[12] = {0};
    if (fread(hdr12, 1, sizeof(hdr12), fp) != sizeof(hdr12)) return RDSI_READ_ERR;
    if (detect_xz_magic(hdr12)) {
        *mode_out = xz;
        return RDSI_SUCCESS;
    }
    if (detect_bz2_level(hdr12) != -1) {
        *mode_out = bzip2;
        return RDSI_SUCCESS;
    }
    if (hdr12[0] != 0x1f || hdr12[1] != 0x8b) {
        *mode_out = raw;
        return RDSI_SUCCESS;
    }
    if (hdr12[2] != 0x08 || !(hdr12[3] & 0x04)) {
        *mode_out = zran;
        return RDSI_SUCCESS;
    }

    uint16_t xlen = decode_u16_le(hdr12 + 10);
    if (xlen < 6 || xlen > 1024) {
        *mode_out = zran;
        return RDSI_SUCCESS;
    }

    uint8_t extra[1024];
    if (fread(extra, 1, xlen, fp) != xlen) return RDSI_READ_ERR;

    for (uint32_t off = 0; off + 4u <= (uint32_t)xlen; ) {
        uint16_t slen = decode_u16_le(extra + off + 2);
        if (off + 4u + slen > (uint32_t)xlen) {
            *mode_out = zran;
            return RDSI_SUCCESS;
        }
        if (extra[off] == 'B' && extra[off + 1] == 'C' && slen == 2) {
            *mode_out = bgzf;
            return RDSI_SUCCESS;
        }
        off += 4u + slen;
    }
    *mode_out = zran;
    return RDSI_SUCCESS;
}

rdsi_input_t * create_rdsi_stream(const char *filename, seek_mode_t file_type, offset zran_span) {
    if (!filename) return NULL;
    size_t fname_len = strlen(filename);

    rdsi_input_t *stream = calloc(1, sizeof(rdsi_input_t));
    if (!stream) return NULL;
    FILE *fp = fopen(filename, "rb");
    if (!fp) {
        free(stream);
        return NULL;
    }
    // auto-detect gzip / BGZF magic when caller requests raw/default
    if (file_type == raw) {
        if (detect_seek_mode(fp, &file_type) != RDSI_SUCCESS) {
            fclose(fp);
            free(stream);
            return NULL;
        }
        rewind(fp);
    }
    stream->filename = malloc(fname_len + 1);
    if (!stream->filename) {
        fclose(fp);
        free(stream);
        return NULL;
    }
    memcpy(stream->filename, filename, fname_len + 1);
    stream->file_type = rds; // refined from magic bytes in read_header_rdsi
    stream->mode = file_type;
    stream->fp = fp;
    switch (file_type) {
        case raw: {
            stream->stream = NULL;
            stream->read = &read_raw;
            stream->skip = &skip_raw;
            stream->seek = &seek_raw;
            stream->position = &position_raw;
            stream->close = NULL;
            break;
        }
        case zran: {
            zran_stream_t *zstream = calloc(1, sizeof(zran_stream_t));
            if (!zstream) {
                #define CLEANUP_STREAM_INIT do { \
                free(stream->filename); \
                free(stream); \
                fclose(fp); \
                } while (0)
                CLEANUP_STREAM_INIT;
                return NULL;
            }
            zstream->fp = fp;
            zstream->indexing = false;
            zstream->span_size = (zran_span > 0) ? zran_span : ZRAN_SPAN_SIZE;
            if (inflateInit2(&(zstream->strm), 47) != Z_OK) {
                CLEANUP_STREAM_INIT;
                free(zstream);
                return NULL;
            }
            stream->stream = (void*)zstream;
            stream->read = &read_zran;
            stream->skip = &skip_zran;
            stream->seek = &seek_zran;
            stream->position = &position_raw;
            stream->close = &close_zran;
            break;
        }
        case bgzf: {
            bgzf_stream_t *bstream = calloc(1, sizeof(bgzf_stream_t));
            if (!bstream) {
                CLEANUP_STREAM_INIT;
                return NULL;
            }
            bgzf_init_block_stream(bstream, fp);
            if (inflateInit2(&(bstream->strm), 31) != Z_OK) {
                CLEANUP_STREAM_INIT;
                free(bstream);
                return NULL;
            }
            stream->stream = (void*)bstream;
            stream->read = &read_block_stream;
            stream->skip = &skip_block_stream;
            stream->seek = &seek_block_stream;
            stream->position = &position_raw;
            stream->close = &close_bgzf;
            break;
        }
        case bzip2: {
            bz2_stream_t *bstream = calloc(1, sizeof(bz2_stream_t));
            if (!bstream) {
                CLEANUP_STREAM_INIT;
                return NULL;
            }
            int level = read_bz2_magic(fp);
            if (level == -1) {
                CLEANUP_STREAM_INIT;
                free(bstream);
                return NULL;
            }
            bz2_init_block_stream(bstream, fp, level);
            stream->stream = (void*)bstream;
            stream->read = &read_block_stream;
            stream->skip = &skip_block_stream;
            stream->seek = &seek_block_stream;
            stream->position = &position_raw;
            stream->close = &close_bz2;
            break;
        }
        case xz: {
            xz_stream_t *xstream = calloc(1, sizeof(xz_stream_t));
            if (!xstream) {
                CLEANUP_STREAM_INIT;
                return NULL;
            }
            xz_init_block_stream(xstream, fp);
            stream->stream = (void*)xstream;
            stream->read = &read_block_stream;
            stream->skip = &skip_block_stream;
            stream->seek = &seek_block_stream;
            stream->position = &position_raw;
            stream->close = &close_xz;
            break;
        }
        default: {
            CLEANUP_STREAM_INIT;
            return NULL;
        }
    }
    return stream;
}

void free_rdsi_input(rdsi_input_t *stream) {
    if (!stream) return;
    if (stream->close) {
        stream->close(stream);
    }
    if (stream->fp) {
        fclose(stream->fp);
    }
    free(stream->stream);
    free(stream->filename);
    free(stream);
    return;
}

static rdsi_return_t close_zran(void *rdsi_in) {
    zran_stream_t *zstream = (zran_stream_t*)((rdsi_input_t*)rdsi_in)->stream;
    inflateEnd(&(zstream->strm));
    return RDSI_SUCCESS;
}

static rdsi_return_t close_bgzf(void *rdsi_in) {
    bgzf_stream_t *bstream = (bgzf_stream_t*)((rdsi_input_t*)rdsi_in)->stream;
    rdsi_block_cache_free(&bstream->base);
    inflateEnd(&(bstream->strm));
    return RDSI_SUCCESS;
}

static rdsi_return_t close_xz(void *rdsi_in) {
    xz_stream_t *xstream = (xz_stream_t*)((rdsi_input_t*)rdsi_in)->stream;
    rdsi_block_cache_free(&xstream->base);
    xz_free_stream(xstream);
    return RDSI_SUCCESS;
}

// return NULL on table allocation failure
// returns (partially) populated index on header parsing failure
rdsi_index_t *build_rdsi_index(rdsi_input_t *stream) {
    if (!stream) return NULL;

    int32_t seek_size;
    switch(stream->mode) {
        case raw:
            seek_size = 0;
            break;
        case zran:
            // chonky bois.
            // 8 uncompressed offset, 8 compressed offset, 1 "the bits"
            // 32768 (32 KiB RFC 1951 DEFLATE window)
            seek_size = 32792;
            break;
        case bzip2:
            seek_size = 24;
            break;
        case xz:
            seek_size = sizeof(rdsi_xz_point_t);
            break;
        case bgzf:
            seek_size = 16;
            break;
    }
    rdsi_index_t *index = calloc(1, sizeof(rdsi_index_t));
    if (!index) return NULL;
    index->names_ref_idx = RDSI_NO_IDX;
    index->class_ref_idx = RDSI_NO_IDX;
    if (stream->filename) {
        size_t flen = strlen(stream->filename);
        index->filename = malloc(flen + 1);
        if (!index->filename) {
            free_rdsi_index(index);
            return NULL;
        }
        memcpy(index->filename, stream->filename, flen + 1);
    }
    index->seek_table.seek_mode = stream->mode;
    index->seek_table.seek_row_bytes = (offset)seek_size;
    // always raw scanning for these because they're in memory not in the rds file
    index->strsxp_lookup = (rdsi_strsxp_lookup_t){
        (rdsi_seek_table_t){raw, sizeof(strsxp_lookup_t), 0, 0, NULL},
        (rdsi_seek_table_t){raw, sizeof(charsxp_lookup_t), 0, 0, NULL}};
    if (stream->mode == zran) {
      zran_stream_t *zstream = (zran_stream_t *)stream->stream;
      zstream->seek_table = &index->seek_table;
      zstream->indexing = true;
      zstream->last_checkpoint_pos = 0;
    } else if (STREAM_MODE_IS_BLOCK(stream->mode)) {
      rdsi_block_stream_t *bstream = (rdsi_block_stream_t *)stream->stream;
      bstream->seek_table = &index->seek_table;
      bstream->indexing = true;
    }
    rdsi_return_t ret_code = read_header_rdsi(stream, index);
    if (ret_code == RDSI_SUCCESS) {
        uint32_t elt_index = RDSI_NO_IDX;
        if (elt_reserve_rows(index, 1, RDSI_NO_IDX, &elt_index) != RDSI_SUCCESS) {
            rdsi_ok_or_fail(stream->position(stream), index, RDSI_MEM_ERR, "Indexing Failure - failed to reserve first element row");
        } else {
            // begin parsing contents. records first error on index so
            // we unconditionally return index after this
            if (index->header.serial_type == rda) {
                read_rdata_root(stream, index, elt_index);
            } else {
                read_item(stream, index, elt_index, RDSI_NO_IDX, false);
            }
        }
    }
    if (stream->mode == zran) {
        ((zran_stream_t *)stream->stream)->indexing = false;
        ((zran_stream_t *)stream->stream)->seek_table = NULL;
    } else if (STREAM_MODE_IS_BLOCK(stream->mode)) {
        ((rdsi_block_stream_t *)stream->stream)->indexing = false;
        ((rdsi_block_stream_t *)stream->stream)->seek_table = NULL;
    }
    free(index->string_hash_table.hash_array);
    index->string_hash_table.hash_array = NULL;
    index->string_hash_table.hashes = (rdsi_table_extent_t){0, 0};
    if (index->first_error.err_code == RDSI_SUCCESS) {
        char val_err[ERR_BUFF_SIZE] = {0};
        if (rdsi_validate_index(index, stream->position(stream),
                                val_err, sizeof(val_err)) != RDSI_SUCCESS) {
            rdsi_ok_or_fail(stream->position(stream), index,
                            RDSI_INTERNAL_ERR, val_err);
        }
    }
    return index;
}

_Static_assert(RDSI_ACTIVE_STREAM_POOL_SIZE >= 1,
               "RDSI_ACTIVE_STREAM_POOL_SIZE must be >= 1");

static rdsi_index_t *g_stream_head = NULL;
static rdsi_index_t *g_stream_tail = NULL;
static int g_stream_count = 0;

static void stream_lru_unlink(rdsi_index_t *index) {
    if (!index || !index->active_stream) return;
    if (index->stream_prev) {
        index->stream_prev->stream_next = index->stream_next;
    } else {
        g_stream_head = index->stream_next;
    }
    if (index->stream_next) {
        index->stream_next->stream_prev = index->stream_prev;
    } else {
        g_stream_tail = index->stream_prev;
    }
    index->stream_prev = NULL;
    index->stream_next = NULL;
    free_rdsi_input(index->active_stream);
    index->active_stream = NULL;
    g_stream_count--;
}

static void stream_lru_push_head(rdsi_index_t *index) {
    index->stream_prev = NULL;
    index->stream_next = g_stream_head;
    if (g_stream_head) {
        g_stream_head->stream_prev = index;
    } else {
        g_stream_tail = index;
    }
    g_stream_head = index;
    g_stream_count++;
}

void rdsi_close_stream(rdsi_index_t *index) {
    if (!index || !index->active_stream) return;
    stream_lru_unlink(index);
 
}

rdsi_input_t *rdsi_acquire_stream(rdsi_index_t *index) {
    if (!index || !index->filename) return NULL;
    if (index->active_stream) {
        if (index != g_stream_head) {
            stream_lru_unlink(index);
            stream_lru_push_head(index);
        }
        return index->active_stream;
    }
    if (g_stream_count >= RDSI_ACTIVE_STREAM_POOL_SIZE && g_stream_tail) {
        rdsi_close_stream(g_stream_tail);
    }
    rdsi_input_t *s = create_rdsi_stream(index->filename, index->header.seek_mode, 0);
    if (!s) return NULL;
    rdsi_set_seek_table(index, s);
    s->serial_mode = index->header.serial_mode;
    index->active_stream = s;
    stream_lru_push_head(index);
    return s;
}

void free_rdsi_index(rdsi_index_t *index) {
    if (!index) return;
    rdsi_close_stream(index);
    free(index->elt_table.elt_table);
    rdsi_pool_free(&index->string_pool);
    free(index->string_hash_table.hash_array);
    free(index->name_table.name_table);
    free(index->class_table.name_table);
    free(index->ref_table.ref_table);
    free(index->ref_event_table.events);
    free(index->ref_cache.offsets);
    free(index->ref_cache.nbytes);
    rdsi_pool_free(&index->ref_cache.pool);
    free(index->seek_table.seek_data);
    free(index->strsxp_lookup.strsxp_registry.seek_data);
    free(index->strsxp_lookup.charsxp_chkpts.seek_data);
    free(index->header.encod_str);
    free(index->header.raw_header);
    free(index->filename);
    free(index);
    return;
}

static rdsi_return_t read_header_rdsi(rdsi_input_t *stream, rdsi_index_t *index) {
    offset tmppos;
    uint8_t hdr_prefix[18];
    uint32_t prefix_len = 14;
    char buff[2];
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, stream->read(stream, &buff, 2), "Read Failure - serialization mode header");
    if (buff[0] == 'R' && buff[1] == 'D') {
        uint8_t magic[5] = { 'R', 'D', 0, 0, 0 };
        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, stream->read(stream, magic + 2, 3), "Read Failure - RDA magic");
        if ((magic[2] != 'X' && magic[2] != 'B' && magic[2] != 'A') ||
            (magic[3] != '2' && magic[3] != '3') || magic[4] != '\n')
            return rdsi_ok_or_fail(0, index, RDSI_FORMAT_ERR, "Format Failure - invalid RDA magic header");
        memcpy(index->header.magic, magic, 5);
        stream->file_type = rda;
        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, stream->read(stream, &buff, 2), "Read Failure - serialization mode header");
    } else {
        stream->file_type = rds;
    }
    if (buff[1] != '\n')
        return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Format Failure - missing newline after serialization mode");
    if (buff[0] != 'X' && buff[0] != 'B')
        return rdsi_ok_or_fail(tmppos, index, RDSI_UNSUPPORTED_ERR, "Unsupported serialization mode (only X and B supported)");
    hdr_prefix[0] = (uint8_t)buff[0];
    hdr_prefix[1] = (uint8_t)buff[1];
    stream->serial_mode = (serial_mode_t)buff[0];
    index->header.serial_mode = stream->serial_mode;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32_raw(stream, &(index->header.serial_format_vers), hdr_prefix + 2), "Read Failure - serial format version");
    if (index->header.serial_format_vers < 2 || index->header.serial_format_vers >= 256)
        return rdsi_ok_or_fail(tmppos, index, RDSI_UNSUPPORTED_ERR, "Unsupported or cross-endian serialization format version");
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32_raw(stream, &(index->header.format_write_vers), hdr_prefix + 6), "Read Failure - format writer version");
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32_raw(stream, &(index->header.min_read_vers), hdr_prefix + 10), "Read Failure - minimum read version");
    if (index->header.serial_format_vers >= 3) {
        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32_raw(stream, &(index->header.encod_str_bytes), hdr_prefix + 14), "Read Failure - encoded string bytes");
        prefix_len = 18;
        if (index->header.encod_str_bytes < 0)
            return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Format Failure - negative encoding string length");
        if (index->header.encod_str_bytes > 0) {
            tmppos = stream->position(stream);
            index->header.encod_str = calloc((size_t)index->header.encod_str_bytes + 1, sizeof(char));
            if (!index->header.encod_str)
                return rdsi_ok_or_fail(tmppos, index, RDSI_MEM_ERR, "Memory Failure - encoding string allocation");
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, stream->read(stream, index->header.encod_str, (uint64_t)index->header.encod_str_bytes), "Read Failure - encoding string");
        }
    } // absent fields already zeroed by calloc
    uint32_t raw_len = prefix_len + (uint32_t)index->header.encod_str_bytes;
    index->header.raw_header = malloc(raw_len);
    if (!index->header.raw_header)
        return rdsi_ok_or_fail(stream->position(stream), index, RDSI_MEM_ERR, "Memory Failure - raw header allocation");
    memcpy(index->header.raw_header, hdr_prefix, prefix_len);
    if (index->header.encod_str_bytes > 0)
        memcpy(index->header.raw_header + prefix_len, index->header.encod_str, (size_t)index->header.encod_str_bytes);
    index->header.raw_header_nbytes = raw_len;
    index->header.data_start_voffset = stream->position(stream);
    // ref_table_offset, string_pool_offset, name_table_offset left at 0 for now.
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, capture_file_fingerprint(stream, index), "Read Failure - file fingerprint");
    index->header.seek_mode = stream->mode;
    index->header.serial_type = stream->file_type;
    index->header.index_version = CURRENT_INDEX_VERS;
    return RDSI_SUCCESS;
}

static rdsi_return_t update_crc_range(FILE *fp, uint64_t start, uint64_t nbytes,
                                      uLong *crc_inout) {
    if (RDSI_FSEEK(fp, (int64_t)start, SEEK_SET) != 0) return RDSI_READ_ERR;
    uint8_t buf[4096];
    uint64_t rem = nbytes;
    while (rem > 0) {
        size_t chunk = (rem < sizeof(buf)) ? (size_t)rem : sizeof(buf);
        if (fread(buf, 1, chunk, fp) != chunk) return RDSI_READ_ERR;
        *crc_inout = crc32(*crc_inout, buf, (uInt)chunk);
        rem -= chunk;
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t compute_file_crc(FILE *fp, uint64_t fsize,
                                      uint32_t *crc_out) {
    uLong crc = crc32(0L, Z_NULL, 0);
    uint64_t win = (fsize < (uint64_t)RDSI_FPRINT_BYTES) ? fsize : (uint64_t)RDSI_FPRINT_BYTES;
    RDSI_RET_ON_ERR(update_crc_range(fp, 0, win, &crc));
    if (fsize > (uint64_t)RDSI_FPRINT_BYTES) {
        RDSI_RET_ON_ERR(update_crc_range(fp, fsize - win, win, &crc));
    }
    *crc_out = (uint32_t)crc;
    return RDSI_SUCCESS;
}

static rdsi_return_t capture_file_fingerprint(rdsi_input_t *stream, rdsi_index_t *index) {
    FILE *fp = stream->fp;
    if (!fp) return RDSI_UNSUPPORTED_ERR;
    rdsi_stat_t st;
    if (RDSI_FSTAT(fp, &st) != 0) return RDSI_READ_ERR;
    int64_t saved_pos = RDSI_FTELL(fp);
    if (saved_pos < 0) return RDSI_READ_ERR;
    uint32_t file_crc = 0;
    rdsi_return_t crc_rc = compute_file_crc(fp, (uint64_t)st.st_size, &file_crc);
    if (RDSI_FSEEK(fp, saved_pos, SEEK_SET) != 0) return RDSI_READ_ERR;
    RDSI_RET_ON_ERR(crc_rc);
    index->header.target_size = (uint64_t)st.st_size;
    index->header.target_mtime = (int64_t)st.st_mtime;
    index->header.target_crc = file_crc;
    return RDSI_SUCCESS;
}

rdsi_return_t rdsi_index_freshness(const rdsi_index_t *index) {
    if (!index || !index->filename) return RDSI_FORMAT_ERR;
    return rdsi_check_freshness(index, index->filename);
}

rdsi_return_t rdsi_check_index_stream(const rdsi_index_t *index, const rdsi_input_t *stream) {
    if (!index || !stream || !stream->filename) return RDSI_FORMAT_ERR;
    return rdsi_check_freshness(index, stream->filename);
}
rdsi_return_t rdsi_check_freshness(const rdsi_index_t *index, const char *filename) {
    if (!index || !filename || !index->filename || strcmp(index->filename, filename) != 0)
        return RDSI_FORMAT_ERR;
    rdsi_stat_t st;
    if (RDSI_STAT(filename, &st) != 0) return RDSI_READ_ERR;
    if ((uint64_t)st.st_size != index->header.target_size) {
        return RDSI_STALE_SIZE;
    }
    if ((int64_t)st.st_mtime == index->header.target_mtime) {
        return RDSI_SUCCESS;
    }
    // mtime changed (e.g. copied/shared file): verify head/tail CRC32 fingerprint
    FILE *fp = fopen(filename, "rb");
    if (!fp) return RDSI_READ_ERR;
    uint32_t file_crc = 0;
    rdsi_return_t crc_rc = compute_file_crc(fp, (uint64_t)st.st_size, &file_crc);
    fclose(fp);
    RDSI_RET_ON_ERR(crc_rc);
    if (file_crc != index->header.target_crc) {
        return RDSI_STALE_FPRINT;
    }
    return RDSI_SUCCESS;
}

// combine individual bytes of big-endian ints
static inline bool host_is_big_endian(void) {
    const uint16_t probe = 1;
    return *(const uint8_t *)&probe == 0;
}

// as-necessary endianness handling for n element int32 array (INTSXP, LGLSXP payloads)
void decode_int32_block(void *buf, size_t n, serial_mode_t mode) {
    if (mode != 'X' || host_is_big_endian()) return;
    uint8_t *p = (uint8_t *)buf;
    for (size_t i = 0; i < n; i++) {
        uint32_t v = decode_u32_be(p + 4 * i);
        memcpy(p + 4 * i, &v, 4);
    }
}

// As above for n 8-byte elements. Also covers REALSXP payloads: doubles are
// byteswapped the same as 64bit integers
void decode_int64_block(void *buf, size_t n, serial_mode_t mode) {
    if (mode != 'X' || host_is_big_endian()) return;
    uint8_t *p = (uint8_t *)buf;
    for (size_t i = 0; i < n; i++) {
        uint64_t v = decode_u64_be(p + 8 * i);
        memcpy(p + 8 * i, &v, 8);
    }
}

rdsi_return_t read_u32(rdsi_input_t *stream, uint32_t *out) {
    uint8_t b[4];
    RDSI_RET_ON_ERR(stream->read(stream, b, 4));
    if (stream->serial_mode == 'X')
        *out = decode_u32_be(b);
    else
        memcpy(out, b, 4);
    return RDSI_SUCCESS;
}

static rdsi_return_t read_i32_raw(rdsi_input_t *stream, int32_t *out, uint8_t raw_out[4]) {
    RDSI_RET_ON_ERR(stream->read(stream, raw_out, 4));
    uint32_t u32;
    if (stream->serial_mode == 'X')
        u32 = decode_u32_be(raw_out);
    else
        memcpy(&u32, raw_out, 4);
    *out = (int32_t)u32;
    return RDSI_SUCCESS;
}

rdsi_return_t read_i32(rdsi_input_t *stream, int32_t *out) {
    uint32_t u32;
    RDSI_RET_ON_ERR(read_u32(stream, &u32));
    *out = (int32_t)u32;
    return RDSI_SUCCESS;
}

// then return starting offset with guarantee of newbytes free.
offset rdsi_pool_reserve(rdsi_string_pool_t *pool, int64_t newbytes) {
    if (!pool || newbytes < 0) return UINT64_MAX;
    rdsi_return_t failure = RDSI_SUCCESS;
    // grow actual block of characters to fit at least newbytes ... new btyes.
    RDSI_MAYBE_GROW_RAW(pool->pool, pool->pool_nbytes, pool->max_pool_nbytes, newbytes, 16000000, failure);
    if (failure != RDSI_SUCCESS) return UINT64_MAX;
    return (offset) pool->pool_nbytes;
}

// copy nbytes from src into pool, committing pool_nbytes and returning start offset
rdsi_return_t rdsi_pool_append(rdsi_string_pool_t *pool, const void *src,
                               int64_t nbytes, offset *offset_out) {
    if (!pool || nbytes < 0 || (nbytes > 0 && !src)) return RDSI_FORMAT_ERR;

    offset pos = rdsi_pool_reserve(pool, nbytes);
    if (pos == UINT64_MAX) return RDSI_MEM_ERR;
    if (nbytes > 0) {
        memcpy(pool->pool + pos, src, (size_t) nbytes);
    }
    pool->pool_nbytes += nbytes;
    if (offset_out) *offset_out = pos;
    return RDSI_SUCCESS;
}

void rdsi_pool_free(rdsi_string_pool_t *pool) {
    if (!pool) return;
    free(pool->pool);
    pool->pool = NULL;
    pool->pool_nbytes = 0;
    pool->max_pool_nbytes = 0;
}

// index-specific wrappers
static offset string_pool_reserve(rdsi_index_t *index, int32_t length) {
    return rdsi_pool_reserve(&index->string_pool, (int64_t) length);
}

// stream is at the start of the character data
static offset read_into_string_pool(rdsi_input_t *stream, rdsi_index_t *index, int32_t nbytes) {
        offset pos = stream->position(stream);
    if (nbytes <= 0) {
        rdsi_ok_or_fail(pos, index, RDSI_FORMAT_ERR, "Bad Value - non-positive nbytes to read_into_string.");
        return UINT64_MAX;
    }
    char buff[nbytes];

    offset pool_write_head = index->string_pool.pool_nbytes;
    if (rdsi_ok_or_fail(pos, index, stream->read(stream, (void *) &buff, (uint64_t)nbytes), "Read failure - string") != RDSI_SUCCESS)
        return UINT64_MAX;

    offset hoffset = rdsi_hash_string((const char *)&buff, nbytes, pool_write_head, index);
    if (hoffset == UINT64_MAX) return UINT64_MAX;
    // we found an offset for the string before the current write head.
    if (hoffset < pool_write_head) return hoffset;
    offset poolpos = string_pool_reserve(index, nbytes);
    if (hoffset != poolpos) {
        rdsi_ok_or_fail(pos, index, RDSI_MEM_ERR, "Failed to reserve bytes in string pool");
        return UINT64_MAX;
    }

    memcpy(index->string_pool.pool + pool_write_head, &buff, nbytes);
    index->string_pool.pool_nbytes += nbytes;
    return pool_write_head; 
}

// read packed_flag then calls down to read_item_content
static rdsi_return_t read_item(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, uint32_t parent_idx, bool skip) {
    offset tmppos; // for error handling
    uint32_t packed_flags;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &packed_flags), "Read failure - packed flags (u32)");
    return read_item_content(stream, index, row_idx, parent_idx, skip, tmppos, packed_flags, NULL);
}

// row_idx RDSI_NO_IDX means use the first empty row. handled in elt_row_add
// takes packed_flags
static rdsi_return_t read_item_content(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx,
     uint32_t parent_idx, bool skip, offset start_voffset, uint32_t packed_flags,
    rdsi_elt_row_t *row_out) { // row_out NULL means call elt_add_row, otherwise put the new row here instead
    offset tmppos; // for error handling

    rdsi_elt_row_t new_row = RDSI_EMPTY_ELT_ROW;
    new_row.packed_flags          = packed_flags;
    new_row.parent_idx            = parent_idx;
    // IF ref will be used its voffset is the same as the elt voffset
    new_row.start_voffset = start_voffset; // voffset before packed_flags
    int32_t type = RDS_SXPTYPE(new_row.packed_flags);
    switch(type) {
        case REFSXP:
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_refsxp(stream, index, &new_row), "Read Failure - REFSXP");
            break;
        // these go into the reference table
        case SYMSXP:
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_symsxp(stream, index, &new_row), "Read Failure - SYMSXP");
            break;
        case ENVSXP:
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_envsxp(stream, index, &new_row), "Read Failure - ENVSXP");
            break;
        // these 3 are the same
        case PACKAGESXP:
        case NAMESPACESXP:
        case PERSISTSXP:
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_instringvec(stream, index, &new_row), "Read Failure - InStringVec");
            break;
        case EXTPTRSXP:
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_extptrsxp(stream, index, &new_row), "Read Failure - EXTPTRSXP");
            break;
        case WEAKREFSXP: {
            rdsi_ref_row_t new_ref = RDSI_EMPTY_REF_ROW;
            new_ref.ref_voffset = start_voffset;
            new_ref.ref_kind = WEAKREFSXP;
            uint32_t ref_idx = RDSI_NO_IDX;
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, ref_row_add(index, &new_ref, &ref_idx), "Index Failure - WEAKREFSXP ref");
            new_row.body_end_voffset = stream->position(stream);
            index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = new_row.body_end_voffset;
            break;
        }
        case LISTSXP:
        case LANGSXP:
        case DOTSXP:
        case CLOSXP:
        case PROMSXP:
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_pairlist_family(stream, index, &new_row), "Read Failure - pairlist family");
            break;
        case CHARSXP:
        case SPECIALSXP:
        case BUILTINSXP:
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_charsxp_or_prim(stream, index, &new_row), "Read Failure - CHARSXP/primitive");
            break;
        case CPLXSXP:
        case INTSXP:
        case REALSXP:
        case LGLSXP:
        case RAWSXP:
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_atomic_vec(stream, index, row_idx, skip, &new_row), "Read Failure - atomic vector");
            break;
        case STRSXP:
        case VECSXP:
        case EXPRSXP:
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_container_vec(stream, index, row_idx, skip, &new_row), "Read Failure - container vector");
            break;
        // serialization format specific SXPTYPEs
        case NILVALUE_SXP:
        case GLOBALENV_SXP:
        case UNBOUNDVALUE_SXP:
        case MISSINGARG_SXP:
        case BASENAMESPACE_SXP:
        case EMPTYENV_SXP:
        case BASEENV_SXP:
            // empty payload, no attributes no tag
            new_row.body_end_voffset = stream->position(stream);
            new_row.length = 0;
            break;
        case S4SXP:
            RDSI_RET_ON_ERR(read_row_attribs(stream, index, row_idx, skip, false, &new_row));
            break;
        case ALTREP_SXP:
            // info RDS item
            // state RDS item
            // attribs always present
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Altrep info");
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Altrep state");
            RDSI_RET_ON_ERR(read_row_attribs(stream, index, row_idx, skip, false, &new_row));
            break;
        case BCODESXP: {
            int32_t nconst;
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &nconst), "Read failure - BCODESXP nconst");
            if (nconst < 0 ) return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Read Failure - BCODESXP nconst is negative");
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_bc1(stream, index), "Read Failure - Bytecode constant");
            new_row.body_end_voffset = stream->position(stream);
            break;
        }
        default:
          return rdsi_failf(new_row.start_voffset, index, RDSI_UNSUPPORTED_ERR,
                            "Unsupported SEXPTYPE %d", type);
    }
    if (!skip) {
      if (!row_out) {
        RDSI_RET_ON_ERR(elt_row_add(index, &new_row, row_idx));
      } else {
        *row_out = new_row;
      }
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_refsxp(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row) {
    offset tmppos;
    offset start_voffset = new_row->start_voffset;
    uint8_t ref_nbytes = 4;
    uint32_t ref_idx;
    if (RDS_REF_IDX(new_row->packed_flags) != 0) {
        ref_idx = RDS_REF_IDX(new_row->packed_flags);
    } else {
        uint32_t tmp;
        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &tmp), "Read failure - u32");
        if (tmp == 0) {
            return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - ref idx 0");
        }
        ref_idx = tmp;
        ref_nbytes = 8;
    }
    if (ref_idx > index->ref_table.extent.n_used)
        return rdsi_ok_or_fail(start_voffset, index, RDSI_FORMAT_ERR, "Bad Format - REFSXP index out of range");
    new_row->body_end_voffset = stream->position(stream);
    if (new_row->body_end_voffset != start_voffset + ref_nbytes)
        return rdsi_ok_or_fail(start_voffset, index, RDSI_READ_ERR, "Read failure - unexpected stream position after REFSXP");
    RDSI_RET_ON_ERR(rdsi_ok_or_fail(start_voffset, index,
                                    ref_event_add(index, start_voffset, ref_idx, ref_nbytes, 0),
                                    "Index Failure - Failed to add REFSXP event"));
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_symsxp(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row) {
    offset tmppos;
    rdsi_ref_row_t new_ref = RDSI_EMPTY_REF_ROW;
    new_ref.ref_voffset = new_row->start_voffset;
    uint32_t char_flags;
    offset str_offset = UINT64_MAX;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &char_flags), "Read failure u32");
    if (RDS_SXPTYPE(char_flags) != CHARSXP) {
        return rdsi_failf(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - Expected CHARSXP got %d", RDS_SXPTYPE(char_flags));
    }
    int32_t real_len;
    // len read as a u32 but convert to int32_t is the next step
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &real_len), "Read failure i32");
    // -1 (NA_STRING) is not allowed for the SYMSXP case
    if (real_len < 0)
      return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR,
                             "SYMSXP Length < 0");
    if (real_len > 0) { // not including "" case
      str_offset = read_into_string_pool(stream, index, real_len);
      if (str_offset == UINT64_MAX)
        return rdsi_ok_or_fail(
            tmppos, index, RDSI_MEM_ERR,
            "Index Failure - Failed to store SYMSXP string");
      new_ref.str_pool_offset = str_offset;
    }
    new_ref.str_nbytes = real_len;
    new_ref.ref_kind = SYMSXP;
    if (new_row->packed_flags == (uint32_t)SYMSXP && (char_flags & 0xF0000F00u) == 0) {
      new_ref.sym_flags = RDSI_REF_SYM_SYNTH;
      new_ref.char_levels = (uint16_t)(char_flags >> 12);
    }
    uint32_t ref_idx = RDSI_NO_IDX;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, ref_row_add(index, &new_ref, &ref_idx), "Index Failure - SYMSXP ref");
    if (str_offset != UINT64_MAX && real_len == 5) {
      if (memcmp("names", index->string_pool.pool + str_offset, 5) == 0) {
        index->names_ref_idx = ref_idx;
      } else if (memcmp("class", index->string_pool.pool + str_offset, 5) == 0) {
        index->class_ref_idx = ref_idx;
      }
    }
    new_row->length = real_len;
    new_row->n_kids = 0; // no kids for SYMSXP
    new_row->body_end_voffset = stream->position(stream);
    index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = new_row->body_end_voffset;
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_envsxp(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row) {
    // locked int32
    // enclosing env RDS item
    // frame RDS item
    // hashtable RDS item
    // attrib RDS item (ALWAYS there even if HAS_ATTR is false)
    offset tmppos;
    rdsi_ref_row_t new_ref = RDSI_EMPTY_REF_ROW;
    new_ref.ref_voffset = new_row->start_voffset;
    new_ref.ref_kind = ENVSXP;
    uint32_t ref_idx = RDSI_NO_IDX;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, ref_row_add(index, &new_ref, &ref_idx), "Index Failure - ENVSXP ref");
    int32_t locked;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &locked), "Read failure - ENVSXP locked");
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - ENVSXP enclosing env"); // enclosing env
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - ENVSXP frame"); // frame
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - ENVSXP hashtable"); // hashtable
    new_row->body_end_voffset = stream->position(stream);
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - ENVSXP attrib"); // attrib
    new_row->attrib_end_voffset = stream->position(stream);
    index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = new_row->attrib_end_voffset;
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_instringvec(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row) {
    // int32_t MUST BE 0 or error
    // n_strings int32_t
    // n_strings CHARSXP objects
    // no ATTRIBS ever
    // no children ever
    offset tmppos;
    int32_t type = RDS_SXPTYPE(new_row->packed_flags);
    rdsi_ref_row_t new_ref = RDSI_EMPTY_REF_ROW;
    new_ref.ref_voffset = new_row->start_voffset;
    new_ref.ref_kind = (uint8_t) type;
    int32_t reserved; // error if not 0
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &reserved), "Read failure - InStringVec reserved");
    if (reserved != 0) {
        return rdsi_failf(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - InStringVec reserved expected 0 got %d", reserved);
    }
    int32_t n_strings;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &n_strings), "Read failure - InStringVec n_strings");
    if (n_strings < 0 || (type != PERSISTSXP && n_strings < 1)) {
        return rdsi_failf(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - Invalid InStringVec length %d", n_strings);
    }
    int32_t loop_start = 0;
    if (type != PERSISTSXP) { // package or namespace, capture first string
        uint32_t inner_flags;
        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &inner_flags), "Read failure - InStringVec CHARSXP flags");
        if (RDS_SXPTYPE(inner_flags) != CHARSXP) {
            return rdsi_failf(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - Expected CHARSXP got %d", RDS_SXPTYPE(inner_flags));
        }
        int32_t inner_nbytes;
        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &inner_nbytes), "Read failure - InStringVec CHARSXP len");
        if (inner_nbytes < 0)
            return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - Negative package/namespace name length");
        if (inner_nbytes > 0) {
            offset inner_str_offset = read_into_string_pool(stream, index, inner_nbytes);
            if (inner_str_offset == UINT64_MAX)
                return rdsi_ok_or_fail(tmppos, index, RDSI_MEM_ERR, "Index Failure - Failed to store package/namespace name");
            new_ref.str_pool_offset = inner_str_offset;
        }
        new_ref.str_nbytes = inner_nbytes;
        loop_start = 1;
    }
    // skip any remaining strings (ie CHARSXP items, not useful to store in index)
    for (int32_t i = loop_start; i < n_strings; i++) {
        RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true),
                             "Read failure - InStringVec element %d", i);
    }
    uint32_t ref_idx = RDSI_NO_IDX;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, ref_row_add(index, &new_ref, &ref_idx), "Index Failure - InStringVec ref");
    new_row->body_end_voffset = stream->position(stream);
    index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = new_row->body_end_voffset;
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_extptrsxp(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row) {
    // register ref first b/c PROT/TAG can refer to it
    // PROT RDS item (skip)
    // TAG RDS item (skip)
    // ATTRIB ONLY IF RDS_HASATTR - item (skip)
    // no children ever. no self payload ever (c level ptr not captured)
    offset tmppos;
    rdsi_ref_row_t new_ref = RDSI_EMPTY_REF_ROW;
    new_ref.ref_voffset = new_row->start_voffset;
    new_ref.ref_kind = EXTPTRSXP;
    uint32_t ref_idx = RDSI_NO_IDX;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, ref_row_add(index, &new_ref, &ref_idx), "Index Failure - EXTPTRSXP ref");
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - EXTPTRSXP PROT"); // PROT
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - EXTPTRSXP TAG"); // TAG
    new_row->body_end_voffset = stream->position(stream);
    if (RDS_HASATTR(new_row->packed_flags)) {
        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - EXTPTRSXP ATTRIB"); // ATTRIB
        new_row->attrib_end_voffset = stream->position(stream);
    }
    index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = stream->position(stream);
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_pairlist_family(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row) {
    // beware thousands of recursions for big LISTSXPs
    offset tmppos;
    int32_t type = RDS_SXPTYPE(new_row->packed_flags);
    bool in_first = true;
    uint32_t cur_flags = new_row->packed_flags;
    // just keep goin instead of recursing
    while(1) {
        if (RDS_HASATTR(cur_flags)) {
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - pairlist ATTRIB");
            if (in_first) {
                new_row->attrib_end_voffset = stream->position(stream);
                in_first = false;
            }
        } else if (in_first) { // in_first but no attribs
            new_row->attrib_end_voffset = UINT64_MAX;
        }
        in_first = false;
        if (RDS_HASTAG(cur_flags)) {
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - pairlist TAG");
        }
        // CAR, FORMALS, PRVALUE
        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - pairlist CAR");
        // CDR handling
        if (type != LISTSXP) { // just recurse in non LISTSXP case
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read failure - pairlist CDR");
            break;
        }
        uint32_t next_flags;
        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &next_flags), "Read failure - LISTSXP next_flags");
        if (RDS_SXPTYPE(next_flags) == NILVALUE_SXP) {
            break;
        } else if (RDS_SXPTYPE(next_flags) == LISTSXP) {
            cur_flags = next_flags;
            // continue on loop
        } else {
            offset cdr_voff = tmppos;
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item_content(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true, cdr_voff, next_flags, NULL), "Read failure - LISTSXP non-LISTSXP CDR");
            break;
        }
    } // end while(1) loop
    new_row->body_end_voffset = stream->position(stream);
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_charsxp_or_prim(rdsi_input_t *stream, rdsi_index_t *index, rdsi_elt_row_t *new_row) {
    // len int32 -1 is NA_STRING (valid CHARSXP only)
    // 0 is ""
    // payload (if len > 0) len bytes
    // no interning into string pool
    // no attributes ever
    // no tag ever
    offset tmppos;
    int32_t type = RDS_SXPTYPE(new_row->packed_flags);
    int32_t nbytes;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &nbytes), "Read Failure - CHARSXP length");
    if (nbytes <= 0 && (type == SPECIALSXP || type == BUILTINSXP)) {
        return rdsi_failf(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - SEXPTYPE %d length is zero", (int)type);
    } else if (nbytes < -1) { // CHARSXP -1 is valid
        return rdsi_failf(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - SEXPTYPE %d length less than -1 %d", (int)type, (int) nbytes);
    }
    if (nbytes > 0) {
        RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, stream->skip(stream, (uint64_t) nbytes),
                             "Read Failure - SEXPTYPE %d payload (%llu) bytes", (int)type, (unsigned long long) nbytes);
    }
    new_row->length = (int64_t) nbytes;
    new_row->body_end_voffset = stream->position(stream);
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_atomic_vec(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx,
                           bool skip, rdsi_elt_row_t *new_row) {
    offset tmppos;
    int32_t type = RDS_SXPTYPE(new_row->packed_flags);
    int valsize = 0;
    switch(type) {
        case INTSXP:
            valsize = 4;
            break;
        case REALSXP:
            valsize = 8;
            break;
        case LGLSXP:
            valsize = 4;
            break;
        case RAWSXP:
            valsize = 1;
            break;
        case CPLXSXP:
            valsize = 16;
            break;
    }
    R_xlen_t length;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_r_xlen_t(stream, index, &length), "Read Failure - xlen_t length");
    new_row->length = (int64_t) length;
    if (length > 0) {
        if ((uint64_t) length > UINT64_MAX / (uint64_t) valsize)
            return rdsi_ok_or_fail(stream->position(stream), index, RDSI_FORMAT_ERR, "Bad Format - atomic vector byte length overflow");
        uint64_t skip_bytes = (uint64_t) length * (uint64_t) valsize;
        RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, stream->skip(stream, skip_bytes),
                             "Read Failure - failed to skip %llu bytes of SEXPTYPE %d payload",
                             (unsigned long long) skip_bytes, (int)type);
    }
    return read_row_attribs(stream, index, row_idx, skip, false, new_row);
}

static rdsi_return_t consume_container_vec(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx,
                              bool skip, rdsi_elt_row_t *new_row) {
    offset tmppos;
    int32_t type = RDS_SXPTYPE(new_row->packed_flags);
    R_xlen_t length;
    bool index_kids = (!skip && type != STRSXP);
    bool register_names;
    // read_r_xlen_t handles the 32 or 64 bit switch
    RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, read_r_xlen_t(stream, index, &length),
                         "Read Failure - SEXPTYPE %d x_len_t length", (int)type);
    new_row->length = (int64_t) length;
    register_names = index_kids && length > 0 && length <= INTERN_NAMES_CUTOFF;

    if (length > 0) {
        uint32_t first_kid_idx = RDSI_NO_IDX;
        if (index_kids) {
            tmppos = stream->position(stream);
            if (length >= (R_xlen_t) UINT32_MAX)
                return rdsi_ok_or_fail(tmppos, index, RDSI_UNSUPPORTED_ERR, "Indexing Failure - container length exceeds 32-bit elt index limit");
            RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, elt_reserve_rows(index, (uint64_t) length, RDSI_NO_IDX, &first_kid_idx),
                                 "Indexing Failure - failed to reserve %llu child elt rows", (unsigned long long) length);
            new_row->first_elt_idx = first_kid_idx;
            new_row->n_kids = (uint32_t) length;
        }
        if (type == STRSXP) {
            strsxp_lookup_t strsxp_reg_row;
            strsxp_reg_row.pos_in_strsxp = index->strsxp_lookup.charsxp_chkpts.n_seek_rows;
            strsxp_reg_row.voffset = new_row->start_voffset;
            RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, append_seek_row(&index->strsxp_lookup.strsxp_registry, &strsxp_reg_row, sizeof(strsxp_lookup_t)), 
                "Failed to register STRSXP for CHARSXP checkpoint recording");
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_strsxp(stream, index, length), "Read Failure - STRSXP elements");
        } else {
            for (R_xlen_t i = 0; i < length; i++) {
                RDSI_LOGF_RET_ON_ERR(tmppos, stream, index,
                                     read_item(stream, index, index_kids ? first_kid_idx + (uint32_t) i : RDSI_NO_IDX, row_idx, !index_kids),
                                     "Read failed - element %llu of SEXPTYPE %d", (unsigned long long) i, (int)type);
            }
        }
    }
    return read_row_attribs(stream, index, row_idx, skip, register_names, new_row);
}

static rdsi_return_t ref_event_add(rdsi_index_t *index, offset voffset,
                                   uint32_t ref_idx, uint8_t nbytes, uint8_t is_def) {
    rdsi_return_t failure;
    rdsi_ref_event_t ev = {
        .voffset = voffset,
        .ref_idx = ref_idx,
        .nbytes  = nbytes,
        .is_def  = is_def
    };
    RDSI_TABLE_PUSH(index->ref_event_table.events,
                    index->ref_event_table.extent, ev, 65536, failure);
    return failure;
}

// add row to ref table and write 1-based index to *ref_idx_out
static rdsi_return_t ref_row_add(rdsi_index_t *index, rdsi_ref_row_t *new_row, uint32_t *ref_idx_out) {
    rdsi_return_t failure;
    RDSI_MAYBE_GROW(index->ref_table.ref_table, index->ref_table.extent, 1, 16384, failure);
    if (failure) {
        return rdsi_failf(new_row->ref_voffset, index, failure,
                          "Index Failure - Failed to add row %llu to ref table",
                          (unsigned long long) index->ref_table.extent.n_used);
    }
    uint32_t next_idx = index->ref_table.extent.n_used;
    failure = ref_event_add(index, new_row->ref_voffset, next_idx + 1, 0, 1);
    if (failure) {
        return rdsi_failf(new_row->ref_voffset, index, failure,
                          "Index Failure - Failed to add row %llu to ref table",
                          (unsigned long long) index->ref_table.extent.n_used);
    }
    index->ref_table.ref_table[next_idx] = *new_row;
    // n is last index + 1 b/c 0-indexed
    index->ref_table.extent.n_used = next_idx + 1;
    if (ref_idx_out) *ref_idx_out = next_idx + 1;
    return RDSI_SUCCESS;
}

// *always* add nrows to array, writes start index to *start_idx_out
static rdsi_return_t elt_reserve_rows(rdsi_index_t *index, uint64_t nrows, uint32_t curstart, uint32_t *start_idx_out) {
    uint64_t start = (curstart == RDSI_NO_IDX) ? (uint64_t) index->elt_table.extent.n_used : (uint64_t) curstart;
    rdsi_return_t failure;
    RDSI_MAYBE_GROW_RAW(index->elt_table.elt_table, start, index->elt_table.extent.n_alloc, nrows, 2000000, failure);
    RDSI_RET_ON_ERR(failure);
    if (start + nrows > index->elt_table.extent.n_used)
        index->elt_table.extent.n_used = (uint32_t) (start + nrows);
    if (start_idx_out) *start_idx_out = (uint32_t) start;
    return RDSI_SUCCESS;
}

static rdsi_return_t elt_row_add(rdsi_index_t *index, rdsi_elt_row_t *newrow, uint32_t idx) {
    if (idx == RDSI_NO_IDX) {
        if (index->elt_table.extent.n_used >= UINT32_MAX - 1)
            return rdsi_ok_or_fail(newrow->start_voffset, index, RDSI_MEM_ERR, "Index Failure - elt table exceeds 32-bit index limit");
        idx = index->elt_table.extent.n_used;
    }
    uint32_t idx_out = RDSI_NO_IDX;
    rdsi_return_t failure = elt_reserve_rows(index, 1, idx, &idx_out);
    if (failure != RDSI_SUCCESS || idx_out != idx) {
        return rdsi_failf(newrow->start_voffset, index, failure != RDSI_SUCCESS ? failure : RDSI_MEM_ERR,
                          "Index Failure - Failed to add row %u to elt table", idx);
    }
    index->elt_table.elt_table[idx_out] = *newrow;
    if (idx_out + 1 > index->elt_table.extent.n_used)
        index->elt_table.extent.n_used = idx_out + 1;
    return RDSI_SUCCESS;
}


static inline void record_dup_pair(rdsi_name_row_t *rows, uint32_t prev, uint32_t cur) {
    if (rows[prev].dup_name_pos == 0) {
        rows[prev].dup_name_pos = 1;
        rows[cur].dup_name_pos = 2;
    } else {
        rows[cur].dup_name_pos = rows[prev].dup_name_pos + 1;
    }
}

static rdsi_return_t mark_duplicate_names(rdsi_name_row_t *rows, uint32_t n) {
    if (n <= 1) return RDSI_SUCCESS;

    size_t cap = 16;
    while (cap < (size_t)n * 2) cap *= 2;
    uint32_t *ht = calloc(cap, sizeof(uint32_t));
    if (!ht) return RDSI_MEM_ERR;

    size_t mask = cap - 1;
    for (uint32_t i = 0; i < n; i++) {
        if (rows[i].str_nbytes <= 0) continue;
        uint64_t h = (rows[i].str_offset ^ (rows[i].str_offset >> 30)) * 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27;
        size_t slot = (size_t)(h & mask);
        bool matched = false;
        while (ht[slot] != 0) {
            uint32_t prev = ht[slot] - 1;
            if (rows[prev].str_offset == rows[i].str_offset &&
                rows[prev].str_nbytes == rows[i].str_nbytes) {
                record_dup_pair(rows, prev, i);
                ht[slot] = i + 1;
                matched = true;
                break;
            }
            slot = (slot + 1) & mask;
        }
        if (!matched) ht[slot] = i + 1;
    }
    free(ht);
    return RDSI_SUCCESS;
}

static rdsi_return_t name_reserve_rows(rdsi_name_table_t *table, uint32_t curstart, uint32_t newrows, uint32_t *start_idx_out) {
    uint64_t start = (curstart == RDSI_NO_IDX) ? (uint64_t) table->extent.n_used : (uint64_t) curstart;
    rdsi_return_t failure;
    RDSI_MAYBE_GROW_RAW(table->name_table, start, table->extent.n_alloc, newrows, 4096, failure);
    RDSI_RET_ON_ERR(failure);
    if (start_idx_out) *start_idx_out = (uint32_t) start;
    return RDSI_SUCCESS;
}


// receives stream positioned at a STRSXP
static rdsi_return_t read_strsxp_into_table(rdsi_input_t *stream, rdsi_index_t *index,
                                            uint32_t packed_flags,
                                            rdsi_name_table_t *dest_table,
                                            bool preserve_na,
                                            bool index_attrs, uint32_t parent_idx,
                                            uint32_t *first_attr_idx_out,
                                            uint32_t *n_attrs_out,
                                            offset *body_end_out,
                                            const char *label,
                                            uint32_t *start_idx_out) {
    uint32_t char_flags;
    int32_t cur_nbytes;
    R_xlen_t length;
    offset str_pool_offset;
    uint32_t start_idx;
    offset tmppos;
    rdsi_name_row_t cur_name = {0};
    // length (num of CHARSXPs)
    RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, read_r_xlen_t(stream, index, &length), "Read Failure - %s length", label);
    if (length < 0 || dest_table->extent.n_used >= RDSI_NO_IDX ||
        length >= (R_xlen_t) (RDSI_NO_IDX - dest_table->extent.n_used)) {
        return rdsi_failf(tmppos, index, RDSI_FORMAT_ERR, "Bad Value - %s length out of range", label);
    }
    RDSI_LOGF_RET_ON_ERR(tmppos, stream, index,
                         name_reserve_rows(dest_table, RDSI_NO_IDX, (uint32_t) length, &start_idx),
                         "Indexing Failure - failed to reserve %s table elements.", label);
    for (uint32_t i = 0; i < (uint32_t) length; i++) {
        RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &char_flags), "Read Failure - %s element packed flags", label);
        if (RDS_SXPTYPE(char_flags) != CHARSXP) {
            return rdsi_failf(tmppos, index, RDSI_FORMAT_ERR, "Bad Value - %s element not a CHARSXP", label);
        }
        RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &cur_nbytes), "Read Failure - %s element nbytes", label);
        if (cur_nbytes > 0) {
          tmppos = stream->position(stream);
          str_pool_offset = read_into_string_pool(stream, index, cur_nbytes);
          if (str_pool_offset == UINT64_MAX) {
            return rdsi_failf(tmppos, index, RDSI_MEM_ERR,
                              "Indexing Failure - failed to add string entry %u to %s table.",
                              i, label);
          }
          cur_name.str_offset = str_pool_offset;
          cur_name.str_nbytes = cur_nbytes;
        } else if (cur_nbytes < -1) {
          return rdsi_failf(tmppos, index, RDSI_FORMAT_ERR, "Bad Value - %s element length < -1", label);
        } else if (preserve_na && cur_nbytes == -1) {
          cur_name.str_offset = UINT64_MAX;
          cur_name.str_nbytes = -1;
        } else {
          cur_name.str_offset = UINT64_MAX;
          cur_name.str_nbytes = 0;
        }

        dest_table->name_table[start_idx + i] = cur_name;
    }
    if (dest_table == &index->name_table) {
        RDSI_LOGF_RET_ON_ERR(tmppos, stream, index,
                             mark_duplicate_names(dest_table->name_table + start_idx, (uint32_t) length),
                             "Indexing Failure - failed to mark duplicate %s entries.", label);
    }
    if (body_end_out) *body_end_out = stream->position(stream);
    if (RDS_HASATTR(packed_flags)) {
        RDSI_LOGF_RET_ON_ERR(tmppos, stream, index,
                             read_attribs(stream, index, false, NULL, index_attrs, parent_idx,
                                          first_attr_idx_out, n_attrs_out),
                             "Read Failure - Attributes on %s", label);
    }
    dest_table->extent.n_used += (uint32_t) length;
    if (start_idx_out) *start_idx_out = start_idx;
    return RDSI_SUCCESS;
}

rdsi_return_t rdsi_failf(offset fail_voffset, rdsi_index_t *index, rdsi_return_t code, const char *fmt, ...) {
    if (code == RDSI_SUCCESS || index->first_error.err_code != RDSI_SUCCESS) {
        return code;
    }
    index->first_error.err_code = code;
    index->first_error.fail_voffset = fail_voffset;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(index->first_error.msg, sizeof(index->first_error.msg), fmt, ap);
    va_end(ap);
    return code;
}

rdsi_return_t rdsi_ok_or_fail(offset fail_voffset, rdsi_index_t *index, rdsi_return_t code, const char *msg) {
    return rdsi_failf(fail_voffset, index, code, "%s", msg);
}

static rdsi_return_t read_row_attribs(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, bool skip, bool register_names, rdsi_elt_row_t *row) {
    offset tmppos;
    row->body_end_voffset = stream->position(stream);
    if (RDS_SXPTYPE(row->packed_flags) != ALTREP_SXP && !RDS_HASATTR(row->packed_flags)) {
        return RDSI_SUCCESS;
    }
    uint32_t name_idx_out = RDSI_NO_IDX;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index,
                        read_attribs(stream, index, register_names,
                                     register_names ? &name_idx_out : NULL,
                                     !skip, row_idx,
                                     &row->first_attr_elt_idx, &row->n_attrib),
                        "Read Failure - attributes");
    if (register_names && name_idx_out != RDSI_NO_IDX) {
        row->first_names_idx = name_idx_out;
    }
    row->attrib_end_voffset = stream->position(stream);
    return RDSI_SUCCESS;
}

// Read a pairlist TAG (REFSXP pointing to SYMSXP, or inline SYMSXP) and
// return its 1-based ref_table index in *tag_ref_idx_out.
static rdsi_return_t read_tag_ref(rdsi_input_t *stream, rdsi_index_t *index,
                                  uint32_t *tag_ref_idx_out) {
    offset tmppos;
    uint32_t tag_flags;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &tag_flags), "Read Failure - Tag");
    if (RDS_SXPTYPE(tag_flags) == REFSXP) {
        offset tag_start_voffset = tmppos;
        uint8_t tag_nbytes = 4;
        uint32_t cur_ref_idx = RDS_REF_IDX(tag_flags);
        if (cur_ref_idx == 0) {
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &cur_ref_idx), "Read Failure - Extended REFSXP tag");
            if (cur_ref_idx == 0)
                return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - ref idx 0 on tag");
            tag_nbytes = 8;
        }
        if (cur_ref_idx > index->ref_table.extent.n_used)
            return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - tag REFSXP index out of range");
        if (index->ref_table.ref_table[cur_ref_idx - 1].ref_kind != SYMSXP)
            return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - tag REFSXP does not refer to SYMSXP");
        if (stream->position(stream) != tag_start_voffset + tag_nbytes)
            return rdsi_ok_or_fail(tag_start_voffset, index, RDSI_READ_ERR, "Read Failure - unexpected stream position after tag REFSXP");
        RDSI_RET_ON_ERR(rdsi_ok_or_fail(tag_start_voffset, index,
                                        ref_event_add(index, tag_start_voffset, cur_ref_idx, tag_nbytes, 0),
                                        "Index Failure - Failed to add tag REFSXP event"));
        *tag_ref_idx_out = cur_ref_idx;
        return RDSI_SUCCESS;
    } else if (RDS_SXPTYPE(tag_flags) == SYMSXP) {
        RDSI_RET_ON_ERR(rdsi_ok_or_fail(tmppos, index,
                                        read_item_content(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true, tmppos, tag_flags, NULL),
                                        "Read Failure - TAG symbol"));
        *tag_ref_idx_out = (uint32_t) index->ref_table.extent.n_used;
        return RDSI_SUCCESS;
    }
    return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Invalid tag on pairlist node");
}

// Reserve contiguous elt_table rows for buffered scratch_rows, copy them in,
// and patch parent_idx on each row's kids and attributes.
static rdsi_return_t commit_scratch_elt_rows(rdsi_index_t *index,
                                             rdsi_elt_row_t *scratch_rows,
                                             uint32_t n_rows, offset voff,
                                             uint32_t *first_idx_out) {
    uint32_t first_idx = RDSI_NO_IDX;
    RDSI_RET_ON_ERR(rdsi_failf(voff, index,
                               elt_reserve_rows(index, n_rows, RDSI_NO_IDX, &first_idx),
                               "Indexing Failure - failed to reserve element rows for %u items",
                               n_rows));
    for (uint32_t i = 0; i < n_rows; i++) {
        RDSI_RET_ON_ERR(rdsi_ok_or_fail(voff, index,
                                        elt_row_add(index, scratch_rows + i, first_idx + i),
                                        "Failed to add buffered elt row."));
        if (scratch_rows[i].n_kids > 0 &&
            scratch_rows[i].first_elt_idx != RDSI_NO_IDX) {
            for (uint32_t k = 0; k < scratch_rows[i].n_kids; k++) {
                index->elt_table.elt_table[scratch_rows[i].first_elt_idx + k].parent_idx = first_idx + i;
            }
        }
        if (scratch_rows[i].n_attrib > 0 &&
            scratch_rows[i].first_attr_elt_idx != RDSI_NO_IDX) {
            for (uint32_t k = 0; k < scratch_rows[i].n_attrib; k++) {
                index->elt_table.elt_table[scratch_rows[i].first_attr_elt_idx + k].parent_idx = first_idx + i;
            }
        }
    }
    if (first_idx_out) *first_idx_out = first_idx;
    return RDSI_SUCCESS;
}

static rdsi_return_t read_rdata_root_inner(rdsi_input_t *stream, rdsi_index_t *index,
                                           uint32_t root_idx, offset start_voffset,
                                           uint32_t cur_flags,
                                           rdsi_elt_row_t **scratch_rows_p,
                                           uint32_t max_nobjs,
                                           rdsi_name_row_t **scratch_names_p,
                                           uint32_t max_nnames) {
    offset tmppos;
    uint32_t nobjs = 0;
    rdsi_elt_row_t root_row = RDSI_EMPTY_ELT_ROW;
    root_row.start_voffset = start_voffset;
    root_row.packed_flags = cur_flags;

    while (RDS_SXPTYPE(cur_flags) == LISTSXP) {
        if (RDS_HASATTR(cur_flags)) {
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index,
                                read_attribs(stream, index, false, NULL, false, RDSI_NO_IDX, NULL, NULL),
                                "Read Failure - Attributes on RData pairlist node");
        }
        rdsi_name_row_t cur_name = { .str_offset = UINT64_MAX, .str_nbytes = 0 };
        if (RDS_HASTAG(cur_flags)) {
            uint32_t tag_ref_idx = RDSI_NO_IDX;
            RDSI_RET_ON_ERR(read_tag_ref(stream, index, &tag_ref_idx));
            rdsi_ref_row_t tag_ref = index->ref_table.ref_table[tag_ref_idx - 1];
            if (tag_ref.str_nbytes > 0) {
                cur_name.str_offset = tag_ref.str_pool_offset;
                cur_name.str_nbytes = tag_ref.str_nbytes;
            }
        }
        offset car_voff;
        uint32_t car_flags;
        RDSI_LOG_RET_ON_ERR(car_voff, stream, index, read_u32(stream, &car_flags),
                            "Read Failure - RData object packed_flags");
        RDSI_RET_ON_ERR(rdsi_ok_or_fail(car_voff, index,
                                        read_item_content(stream, index, RDSI_NO_IDX, root_idx, false,
                                                          car_voff, car_flags, (*scratch_rows_p) + nobjs),
                                        "Read Failure - RData object value"));
        (*scratch_names_p)[nobjs] = cur_name;
        nobjs++;

        rdsi_return_t grow_err = RDSI_SUCCESS;
        RDSI_MAYBE_GROW_RAW(*scratch_rows_p, nobjs, max_nobjs, 1, 256, grow_err);
        RDSI_RET_ON_ERR(rdsi_ok_or_fail(UINT64_MAX, index, grow_err,
                                        "Indexing Failure - failed to grow RData scratch_rows"));
        RDSI_MAYBE_GROW_RAW(*scratch_names_p, nobjs, max_nnames, 1, 256, grow_err);
        RDSI_RET_ON_ERR(rdsi_ok_or_fail(UINT64_MAX, index, grow_err,
                                        "Indexing Failure - failed to grow RData scratch_names"));

        RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &cur_flags),
                            "Read Failure - RData pairlist next_flags");
    }
    if (RDS_SXPTYPE(cur_flags) != NILVALUE_SXP) {
        return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR,
                               "Bad Format - RData pairlist has non-LISTSXP CDR");
    }

    root_row.body_end_voffset = stream->position(stream);
    if (nobjs > 0) {
        uint32_t first_elt_idx = RDSI_NO_IDX;
        RDSI_RET_ON_ERR(commit_scratch_elt_rows(index, *scratch_rows_p, nobjs,
                                                root_row.body_end_voffset, &first_elt_idx));

        uint32_t first_names_idx = RDSI_NO_IDX;
        RDSI_RET_ON_ERR(rdsi_ok_or_fail(root_row.body_end_voffset, index,
                                        name_reserve_rows(&index->name_table, RDSI_NO_IDX, nobjs, &first_names_idx),
                                        "Indexing Failure - failed to reserve RData object names"));
        memcpy(index->name_table.name_table + first_names_idx,
               *scratch_names_p, nobjs * sizeof(rdsi_name_row_t));
        RDSI_RET_ON_ERR(rdsi_ok_or_fail(root_row.body_end_voffset, index,
                                        mark_duplicate_names(index->name_table.name_table + first_names_idx, nobjs),
                                        "Indexing Failure - failed to mark duplicate RData object names"));
        index->name_table.extent.n_used += nobjs;

        root_row.length = (int64_t) nobjs;
        root_row.n_kids = nobjs;
        root_row.first_elt_idx = first_elt_idx;
        root_row.first_names_idx = first_names_idx;
    }

    return rdsi_ok_or_fail(start_voffset, index,
                           elt_row_add(index, &root_row, root_idx),
                           "Indexing Failure - failed to add RData root row");
}

// Top-level indexer entry point for .RData files (tagged LISTSXP of saved objects,
// or bare NILVALUE_SXP when empty).
static rdsi_return_t read_rdata_root(rdsi_input_t *stream, rdsi_index_t *index,
                                     uint32_t root_idx) {
    offset start_voffset = stream->position(stream);
    offset tmppos;
    uint32_t cur_flags;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &cur_flags),
                        "Read Failure - RData root packed_flags");

    if (RDS_SXPTYPE(cur_flags) == NILVALUE_SXP) {
        rdsi_elt_row_t root_row = RDSI_EMPTY_ELT_ROW;
        root_row.start_voffset = start_voffset;
        root_row.packed_flags = cur_flags;
        root_row.body_end_voffset = stream->position(stream);
        return rdsi_ok_or_fail(start_voffset, index,
                               elt_row_add(index, &root_row, root_idx),
                               "Indexing Failure - failed to add empty RData root row");
    }
    if (RDS_SXPTYPE(cur_flags) != LISTSXP) {
        return rdsi_ok_or_fail(start_voffset, index, RDSI_FORMAT_ERR,
                               "Bad Format - RData root is not LISTSXP or NILVALUE_SXP");
    }

    uint32_t max_nobjs = 16;
    uint32_t max_nnames = 16;
    rdsi_elt_row_t *scratch_rows = calloc(max_nobjs, sizeof(rdsi_elt_row_t));
    rdsi_name_row_t *scratch_names = calloc(max_nnames, sizeof(rdsi_name_row_t));
    if (!scratch_rows || !scratch_names) {
        free(scratch_rows);
        free(scratch_names);
        return rdsi_ok_or_fail(start_voffset, index, RDSI_MEM_ERR,
                               "Indexing Failure - failed to allocate RData root scratch space");
    }

    rdsi_return_t ret = read_rdata_root_inner(stream, index, root_idx, start_voffset,
                                              cur_flags, &scratch_rows, max_nobjs,
                                              &scratch_names, max_nnames);
    free(scratch_rows);
    free(scratch_names);
    return ret;
}

// never adds elements to the elt table
// optionally reads names attribute into names table
static rdsi_return_t read_attribs(rdsi_input_t *stream, rdsi_index_t *index,
     bool capture_names, uint32_t *name_idx_out,
      bool index_attrs, uint32_t parent_idx,
      uint32_t *first_attr_idx_out, uint32_t *n_attrs_out) {
    offset tmppos;
    uint32_t names_idx;
    uint32_t cur_flags, car_flags;
    bool is_names;
    rdsi_return_t failure;
    uint32_t cur_tag_ref_idx = RDSI_NO_IDX;
    rdsi_table_extent_t attr_ext = {0, 16};
    rdsi_elt_row_t *scratch_rows = NULL;
    if (index_attrs) {
      scratch_rows =
          calloc(attr_ext.n_alloc, sizeof(rdsi_elt_row_t));
      if (!scratch_rows) {
        return rdsi_failf(UINT64_MAX, index, RDSI_MEM_ERR,
                          "Indexing Failure - failed to reserve scratch space for up to %u attributes",
                          attr_ext.n_alloc);
      }
    }
    while (1) {
        RDSI_LOG_FREE_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &cur_flags), "Read Failure - Single attribute packed_flags", scratch_rows);
        if (RDS_SXPTYPE(cur_flags) == NILVALUE_SXP) break;
        if (RDS_HASATTR(cur_flags)) {
            // always skip and never capture names on attributes of attributes
            RDSI_LOG_FREE_RET_ON_ERR(tmppos, stream, index, read_attribs(stream, index, false, NULL, false, RDSI_NO_IDX, NULL, NULL), "Read Failure - Attributes on attribute payload", scratch_rows);
        }
        cur_tag_ref_idx = RDSI_NO_IDX;
        is_names = false;
        if (RDS_HASTAG(cur_flags)) {
            RDSI_FREE_RET_ON_ERR(scratch_rows, read_tag_ref(stream, index, &cur_tag_ref_idx));
            is_names = (cur_tag_ref_idx == index->names_ref_idx);
        }
        RDSI_LOG_FREE_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &car_flags), "Read Failure - Attribute CAR flags", scratch_rows);
        if (capture_names && is_names && RDS_SXPTYPE(car_flags) == STRSXP) {
            names_idx = RDSI_NO_IDX;
            RDSI_FREE_RET_ON_ERR(scratch_rows,
                read_strsxp_into_table(stream, index, car_flags,
                                       &index->name_table, false,
                                       false, RDSI_NO_IDX, NULL, NULL,
                                       NULL, "Names", &names_idx));
            if (name_idx_out) *name_idx_out = names_idx;
            cur_tag_ref_idx = index->names_ref_idx;
            if (index_attrs) {
                scratch_rows[attr_ext.n_used]                       = RDSI_EMPTY_ELT_ROW;
                scratch_rows[attr_ext.n_used].packed_flags          = car_flags;
                scratch_rows[attr_ext.n_used].attr_tag_ref_idx      = index->names_ref_idx;
                scratch_rows[attr_ext.n_used].length                = index->name_table.extent.n_used - names_idx;
                scratch_rows[attr_ext.n_used].start_voffset = tmppos;
                scratch_rows[attr_ext.n_used].body_end_voffset   = stream->position(stream);
                scratch_rows[attr_ext.n_used].parent_idx            = parent_idx;
            }
        } else if (index_attrs && index->class_ref_idx != RDSI_NO_IDX &&
                   cur_tag_ref_idx == index->class_ref_idx &&
                   RDS_SXPTYPE(car_flags) == STRSXP) {
            scratch_rows[attr_ext.n_used] = RDSI_EMPTY_ELT_ROW;
            offset body_end = UINT64_MAX;
            uint32_t class_idx = RDSI_NO_IDX;
            RDSI_FREE_RET_ON_ERR(scratch_rows,
                read_strsxp_into_table(
                    stream, index, car_flags, &index->class_table, true,
                    true, parent_idx,
                    &scratch_rows[attr_ext.n_used].first_attr_elt_idx,
                    &scratch_rows[attr_ext.n_used].n_attrib,
                    &body_end, "Class", &class_idx));
            scratch_rows[attr_ext.n_used].packed_flags     = car_flags;
            scratch_rows[attr_ext.n_used].attr_tag_ref_idx = cur_tag_ref_idx;
            scratch_rows[attr_ext.n_used].first_class_idx  = class_idx;
            scratch_rows[attr_ext.n_used].length           = index->class_table.extent.n_used - class_idx;
            scratch_rows[attr_ext.n_used].start_voffset    = tmppos;
            scratch_rows[attr_ext.n_used].body_end_voffset = body_end;
            if (RDS_HASATTR(car_flags)) {
                scratch_rows[attr_ext.n_used].attrib_end_voffset = stream->position(stream);
            }
            scratch_rows[attr_ext.n_used].parent_idx       = parent_idx;
        } else {
            RDSI_FREE_RET_ON_ERR(scratch_rows,
                              rdsi_ok_or_fail(tmppos, index, read_item_content(stream, index, RDSI_NO_IDX, parent_idx, !index_attrs, tmppos, car_flags, index_attrs ? scratch_rows + attr_ext.n_used : NULL), "Read Failure - Attribute value"));
            if (index_attrs) scratch_rows[attr_ext.n_used].attr_tag_ref_idx = cur_tag_ref_idx;
        }
        attr_ext.n_used++;
        if (index_attrs) {
            RDSI_MAYBE_GROW(scratch_rows, attr_ext, 1, 256, failure);
            if (failure) {
                free(scratch_rows);
                return rdsi_failf(UINT64_MAX, index, failure,
                                  "Indexing Failure - failed to reserve scratch space for %u attributes",
                                  attr_ext.n_used + 1);
            }
        }
    }
    tmppos = stream->position(stream);
    uint32_t attr_elt_idx = RDSI_NO_IDX;
    if (index_attrs && attr_ext.n_used > 0) {
      RDSI_FREE_RET_ON_ERR(scratch_rows,
                           commit_scratch_elt_rows(index, scratch_rows, attr_ext.n_used, tmppos, &attr_elt_idx));
      if (n_attrs_out) *n_attrs_out = attr_ext.n_used;
      if (first_attr_idx_out) *first_attr_idx_out = attr_elt_idx;
    }
    free(scratch_rows);
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_bc1( rdsi_input_t *stream, rdsi_index_t *index) {
    int32_t nconst, ctype;
    offset tmppos;
    // code
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Bytecode Code");
    // constant pool
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &nconst), "Read Failure - Bytecode constant pool length");
    if (nconst < 0) return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Read Failure - Bytecode constant pool length is negative");
    for (int32_t i = 0; i < nconst; i++) {
        RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &ctype),
                             "Read Failure - constant pool[%d] type", i);
        switch (ctype) {
            case BCODESXP:
                RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, consume_bc1(stream, index),
                                     "Read Failure - constant pool[%d] BCODESXP", i);
                break;
            case LANGSXP:
            case LISTSXP:
            case BCREPDEF:
            case BCREPREF:
            case ATTRLANGSXP:
            case ATTRLISTSXP:
                RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, consume_bclang(stream, index, ctype),
                                     "Read Failure - constant pool[%d] type %d", i, ctype);
                break;
            default:
                RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true),
                                     "Read Failure - constant pool[%d] value (type %d)", i, ctype);
                break;
        }
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_bclang( rdsi_input_t *stream, rdsi_index_t *index, int32_t type) {
    offset tmppos;
    int32_t val32, real_type;
    // all cases are pure consumption + symbol reference registration
    // we don't care about the values at all for index building
    switch (type) {
        case BCREPREF:
            // don't need to track values, just consume 4 bytes from stream      
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &val32), "Read Failure - Bytecode BCREPREF pos");
            break;
        case BCREPDEF:
        case ATTRLANGSXP:
        case ATTRLISTSXP:
        case LANGSXP:
        case LISTSXP:
            real_type = type;
            if (type == BCREPDEF) {
                RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &val32), "Read Failure - Bytecode BCRPDEF pos");
                RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &real_type), "Read Failure - Bytecode BCRPDEF type");
            }
            if (real_type == ATTRLANGSXP || real_type == ATTRLISTSXP) {
                // consume attributes
                RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_attribs(stream, index, false, NULL, false, RDSI_NO_IDX, NULL, NULL), "Read Failure - Bytecode attributes");
            }
            // consume tag (always), NILVALUE_SXP for no tag
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Bytecode tag");
            // CAR
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &val32), "Read Failure - Bytecode CAR type");
            // recurse into CAR
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_bclang(stream, index, val32), "Read Failure - Bytecode CAR");
            // CDR
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &val32), "Read Failure - Bytecode CDR type");
            // recurse into CDR
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, consume_bclang(stream, index, val32), "Read Failure - Bytecode CDR");
            break;
        default:
            // normal RDS item
            RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Bytecode leaf value");
            break;
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t consume_strsxp(rdsi_input_t *stream, rdsi_index_t *index, R_xlen_t length) {
    uint8_t buf[32768];
    size_t pos = 0;
    size_t avail = 0;
    bool is_xdr = (stream->serial_mode == 'X');
    R_xlen_t last_chkpt_i = 0;
    offset last_chkpt_voff = 0;

    for (R_xlen_t i = 0; i < length; i++) {
        if (avail < 8) {
            if (avail > 0 && pos > 0) {
                memmove(buf, buf + pos, avail);
            }
            pos = 0;
            size_t want = sizeof(buf) - avail;
            uint64_t rem_u = (uint64_t)(length - i);
            if (rem_u <= (uint64_t)(sizeof(buf) / 8)) {
                size_t max_safe = (size_t)(rem_u * 8) - avail;
                if (max_safe < want) want = max_safe;
            }
            offset tmppos;
            RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, stream->read(stream, buf + avail, (uint64_t)want),
                                 "Read Failure - STRSXP[%llu] CHARSXP header", (unsigned long long) i);
            avail += want;
        }

        offset elt_voff = stream->position(stream) - (offset)avail;
        if (i == 0 || (i - last_chkpt_i) >= STRSXP_CHKPT_STRIDE ||
            (elt_voff - last_chkpt_voff) >= STRSXP_CHKPT_BYTES) {
            offset tmppos;
            charsxp_lookup_t chk_row = { .pos_in_string = (offset)i, .voffset = elt_voff };
            RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, append_seek_row(&index->strsxp_lookup.charsxp_chkpts, &chk_row, sizeof(charsxp_lookup_t)),
                                 "Failed to record CHARSXP checkpoint at index %lu", (unsigned long) i);
            last_chkpt_i = i;
            last_chkpt_voff = elt_voff;
        }
        uint32_t cflags;
        int32_t nbytes;
        if (is_xdr) {
            cflags = decode_u32_be(buf + pos);
            nbytes = (int32_t)decode_u32_be(buf + pos + 4);
        } else {
            memcpy(&cflags, buf + pos, 4);
            memcpy(&nbytes, buf + pos + 4, 4);
        }
        if (RDS_SXPTYPE(cflags) != CHARSXP) {
            return rdsi_ok_or_fail(elt_voff, index, RDSI_FORMAT_ERR, "Bad Format - non-CHARSXP inside STRSXP");
        }
        if (nbytes < -1) {
            return rdsi_ok_or_fail(elt_voff + 4, index, RDSI_FORMAT_ERR, "Bad Format - CHARSXP length less than -1");
        }

        pos += 8;
        avail -= 8;
        if (nbytes > 0) {
            uint64_t nb = (uint64_t)nbytes;
            if (nb <= avail) {
                pos += (size_t)nb;
                avail -= (size_t)nb;
            } else {
                uint64_t rem_skip = nb - (uint64_t)avail;
                pos = 0;
                avail = 0;
                offset tmppos;
                RDSI_LOGF_RET_ON_ERR(tmppos, stream, index, stream->skip(stream, rem_skip),
                                     "Read Failure - STRSXP[%llu] CHARSXP payload (%llu bytes)",
                                     (unsigned long long) i, (unsigned long long) rem_skip);
            }
        }
    }
 
    return RDSI_SUCCESS;
}

static rdsi_return_t read_raw(void *rdsi_in, void *buf, uint64_t n) {
    rdsi_return_t ret;
    FILE *fp = ((rdsi_input_t *)rdsi_in)->fp;
    int64_t read_out = fread(buf, 1, (size_t)n, fp);
    ((rdsi_input_t *)rdsi_in)->pos += (offset)read_out;
    ret = (offset) read_out != n ? RDSI_READ_ERR : RDSI_SUCCESS;
    return ret;
}

#define RDSI_SMALL_SKIP_MAX 4096

static rdsi_return_t skip_raw(void *rdsi_in, uint64_t n) {
    FILE *fp = ((rdsi_input_t *)rdsi_in)->fp;
    if (n <= RDSI_SMALL_SKIP_MAX) {
        uint8_t sink[RDSI_SMALL_SKIP_MAX];
        size_t read_out = fread(sink, 1, (size_t)n, fp);
        ((rdsi_input_t *)rdsi_in)->pos += (offset)read_out;
        return (read_out == (size_t)n) ? RDSI_SUCCESS : RDSI_READ_ERR;
    }
    int64_t seek_out = RDSI_FSEEK(fp, (int64_t)n, SEEK_CUR);
    if (seek_out == 0) ((rdsi_input_t *)rdsi_in)->pos += n;
    return (seek_out == 0) ? RDSI_SUCCESS : RDSI_READ_ERR;
}

static rdsi_return_t seek_raw(void *rdsi_in, offset pos) {
    offset cur = ((rdsi_input_t *)rdsi_in)->pos;
    if (pos == cur) return RDSI_SUCCESS;
    if (pos > cur && (pos - cur) <= RDSI_SMALL_SKIP_MAX) {
        return skip_raw(rdsi_in, pos - cur);
    }
    FILE *fp = ((rdsi_input_t *)rdsi_in)->fp;
    int64_t seek_out = RDSI_FSEEK(fp, (int64_t)pos, SEEK_SET);
    if (seek_out == 0) ((rdsi_input_t *)rdsi_in)->pos = pos;
    return (seek_out == 0) ? RDSI_SUCCESS : RDSI_READ_ERR;
}

static offset position_raw(void *rdsi_in) {
    return ((rdsi_input_t *)rdsi_in)->pos;
}

rdsi_return_t read_r_xlen_t(rdsi_input_t *stream, rdsi_index_t *index, R_xlen_t *buf) {
    uint32_t lo, hi;
    int32_t len;
    R_xlen_t out;
    offset tmppos;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_i32(stream, &len), "Read Failure - initial 32 bits of r_xlen_t");
    if (len < -1) return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Value - R_xlen_t initial 32-bit < -1");
    if (len >= 0) {
        *buf = (R_xlen_t)len;
        return RDSI_SUCCESS;
    }
    lo = 0;
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &hi), "Read Failure - R_xlen_t hi failed");
    RDSI_LOG_RET_ON_ERR(tmppos, stream, index, read_u32(stream, &lo), "Read Failure - R_xlen_t lo failed");

    out = (R_xlen_t)(((uint64_t)hi) << 32 | (uint64_t)lo);
    if (out < 0) return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Read Failure - R_xlen_t negative 64bit value.");
    *buf = out;
    return RDSI_SUCCESS;
}

typedef struct {
    const char *name;
    uint32_t len;
} rdsi_sxp_str_t;

#define RDSI_SXP_ENTRY(sxp) [sxp] = { #sxp, sizeof(#sxp) - 1 }
static const rdsi_sxp_str_t RDS_SXPTYPE_TABLE[256] = {
    // basic "real" SEXP types
    RDSI_SXP_ENTRY(NILSXP),
    RDSI_SXP_ENTRY(SYMSXP),
    RDSI_SXP_ENTRY(LISTSXP),
    RDSI_SXP_ENTRY(CLOSXP),
    RDSI_SXP_ENTRY(ENVSXP),
    RDSI_SXP_ENTRY(PROMSXP),
    RDSI_SXP_ENTRY(LANGSXP),
    RDSI_SXP_ENTRY(SPECIALSXP),
    RDSI_SXP_ENTRY(BUILTINSXP),
    RDSI_SXP_ENTRY(CHARSXP),
    RDSI_SXP_ENTRY(LGLSXP),
    RDSI_SXP_ENTRY(INTSXP),
    RDSI_SXP_ENTRY(REALSXP),
    RDSI_SXP_ENTRY(CPLXSXP),
    RDSI_SXP_ENTRY(STRSXP),
    RDSI_SXP_ENTRY(DOTSXP),
    RDSI_SXP_ENTRY(ANYSXP),
    RDSI_SXP_ENTRY(VECSXP),
    RDSI_SXP_ENTRY(EXPRSXP),
    RDSI_SXP_ENTRY(BCODESXP),
    RDSI_SXP_ENTRY(EXTPTRSXP),
    RDSI_SXP_ENTRY(WEAKREFSXP),
    RDSI_SXP_ENTRY(RAWSXP),
    RDSI_SXP_ENTRY(S4SXP),
    // Serialization specific additional types
    RDSI_SXP_ENTRY(ALTREP_SXP),
    RDSI_SXP_ENTRY(ATTRLISTSXP),
    RDSI_SXP_ENTRY(ATTRLANGSXP),
    RDSI_SXP_ENTRY(BASEENV_SXP),
    RDSI_SXP_ENTRY(EMPTYENV_SXP),
    RDSI_SXP_ENTRY(BCREPREF),
    RDSI_SXP_ENTRY(BCREPDEF),
    RDSI_SXP_ENTRY(GENERICREFSXP),
    RDSI_SXP_ENTRY(CLASSREFSXP),
    RDSI_SXP_ENTRY(PERSISTSXP),
    RDSI_SXP_ENTRY(PACKAGESXP),
    RDSI_SXP_ENTRY(NAMESPACESXP),
    RDSI_SXP_ENTRY(BASENAMESPACE_SXP),
    RDSI_SXP_ENTRY(MISSINGARG_SXP),
    RDSI_SXP_ENTRY(UNBOUNDVALUE_SXP),
    RDSI_SXP_ENTRY(GLOBALENV_SXP),
    RDSI_SXP_ENTRY(NILVALUE_SXP),
    RDSI_SXP_ENTRY(REFSXP)
};

const char *rds_type_to_sxpstr(uint32_t sxptype) {
    if (sxptype > 255u) return NULL;
    return RDS_SXPTYPE_TABLE[sxptype].name;
}

uint32_t rds_sxptype_strlen(uint32_t sxptype) {
    if (sxptype > 255u) return 0;
    return RDS_SXPTYPE_TABLE[sxptype].len;
}

#define RDSI_STRERR_ENTRY(code) [-(code)] = #code

// pos in table is -code
static const char *const RDSI_STRERR_TABLE[RDSI_N_ERRCODES] = {
    RDSI_STRERR_ENTRY(RDSI_SUCCESS),
    RDSI_STRERR_ENTRY(RDSI_READ_ERR),
    RDSI_STRERR_ENTRY(RDSI_MEM_ERR),
    RDSI_STRERR_ENTRY(RDSI_FORMAT_ERR),
    RDSI_STRERR_ENTRY(RDSI_UNSUPPORTED_ERR),
    RDSI_STRERR_ENTRY(RDSI_UNKNOWN_ERR),
    RDSI_STRERR_ENTRY(RDSI_WRITE_ERR),
    RDSI_STRERR_ENTRY(RDSI_STALE_SIZE),
    RDSI_STRERR_ENTRY(RDSI_STALE_MTIME),
    RDSI_STRERR_ENTRY(RDSI_INTERNAL_ERR),
    RDSI_STRERR_ENTRY(RDSI_STALE_FPRINT),
    RDSI_STRERR_ENTRY(RDSI_INVALID_PATH)
};

const char *rdsi_strerror(rdsi_return_t errcode) {
    if (errcode <= -1 * RDSI_N_ERRCODES || errcode > 0) {
        return "unknown error";
    }
    return RDSI_STRERR_TABLE[(uint32_t)(-errcode)];
}

#define RDSI_INSERT_HASH_ROW(slotvar, hash_tab, hash_row)  \
    do { \
        (slotvar) = (hash_row).key & ((hash_tab)->hashes.n_alloc - 1); \
        while ((hash_tab)->hash_array[(slotvar)].pool_offset != UINT64_MAX) \
            (slotvar) = ((slotvar) + 1) & ((hash_tab)->hashes.n_alloc - 1); \
        (hash_tab)->hash_array[(slotvar)] = (hash_row); \
        (hash_tab)->hashes.n_used++; \
    } while (0)

#define STR_HASH_EMPTY_ROW ((string_hash_row_t) {.key = RDSI_NO_IDX, .pool_offset = UINT64_MAX, .nbytes = 0})

static rdsi_return_t grow_str_hash_tab(rdsi_index_t *index) {
    string_hash_table_t old_tab = index->string_hash_table;
    uint32_t newsize = old_tab.hashes.n_alloc == 0 ? 64 : old_tab.hashes.n_alloc * 2;
    string_hash_row_t *new_hash_arr = calloc(newsize, sizeof(string_hash_row_t));
    if (!new_hash_arr) {
        return RDSI_MEM_ERR;
    }
    for (uint32_t i = 0; i < newsize; i++) {
        new_hash_arr[i] = STR_HASH_EMPTY_ROW;
    }
    string_hash_table_t new_tab = { .hash_array = new_hash_arr, .hashes = {0, newsize} };
    uint32_t insert_slot;
    for (uint32_t j = 0; j < old_tab.hashes.n_alloc; j++) {
        if (old_tab.hash_array[j].pool_offset != UINT64_MAX)
            RDSI_INSERT_HASH_ROW(insert_slot, &new_tab, old_tab.hash_array[j]);
    }
    free(index->string_hash_table.hash_array);
    index->string_hash_table = new_tab;
    return RDSI_SUCCESS;
}

offset rdsi_hash_string(const char *str, uint32_t nbytes, offset next_pool_offset, rdsi_index_t *index) {
    rdsi_return_t failure;
    if (index->string_hash_table.hashes.n_alloc == 0) {
        failure = grow_str_hash_tab(index);
        if (failure) return UINT64_MAX;
    }
    uint32_t hkey = (uint32_t)crc32(0L, (const Bytef *)str, nbytes);
    uint32_t h_slot = (uint32_t)(hkey & (index->string_hash_table.hashes.n_alloc - 1));
    string_hash_table_t *hash_tab = &index->string_hash_table;
    string_hash_row_t new_row = {.key = hkey, .nbytes = nbytes, .pool_offset = next_pool_offset};

    // is the first place we look non-empty?
    if (hash_tab->hash_array[h_slot].pool_offset != UINT64_MAX) {
        // if so check it for our string, and if not,
        // scan forward continuing to check until we find either
        // a) our string or b) an empty slot to insert new_row at
        while (hash_tab->hash_array[h_slot].pool_offset != UINT64_MAX &&
             (hkey != hash_tab->hash_array[h_slot].key ||
                nbytes != hash_tab->hash_array[h_slot].nbytes ||
            memcmp(index->string_pool.pool + hash_tab->hash_array[h_slot].pool_offset,
            str, nbytes) != 0)) {
            h_slot = (h_slot + 1) & (index->string_hash_table.hashes.n_alloc - 1);
        }
        // if the current h_slot is occupied its our string, return immediately
        if (hash_tab->hash_array[h_slot].pool_offset != UINT64_MAX) {
            return hash_tab->hash_array[h_slot].pool_offset;
        }
    }
    // check if we need to grow our hash array.
    // rule of thumb keep it < 70% filled, double size each time
    // the doubling is to do least-significant digit masking to get the
    // first slot we check easier (hkey & (size - 1))
    if ((double)hash_tab->hashes.n_used / (double)hash_tab->hashes.n_alloc > .7) {
        failure = grow_str_hash_tab(index);
        if (failure) return UINT64_MAX;
    }

    // insert macro does its own probing so the fact that
    // above may have changed everything's address in the array
    // is not a problem
    RDSI_INSERT_HASH_ROW(h_slot, hash_tab, new_row);
    return index->string_hash_table.hash_array[h_slot].pool_offset;
}

void *rdsi_grow_array(void *array, uint64_t curused, uint64_t curmax,
                      uint64_t n_new, size_t eltsize, uint64_t inflect,
                      uint64_t max_allowed, uint64_t *newmax_out,
                      rdsi_return_t *err_out) {
    // if needed is bigger than the structs themselves can handle, error immediately
    if (curused > max_allowed || n_new > max_allowed - curused) {
        *err_out = RDSI_UNSUPPORTED_ERR;
        return array;
    }
    uint64_t needed = curused + n_new;
    uint64_t newmax = curmax;

    if (needed <= newmax) {
        *newmax_out = newmax;
        *err_out = RDSI_SUCCESS;
        return array;
    }

    if (newmax == 0) newmax = 4;

    while (newmax < needed) {
        uint64_t add = (newmax < inflect ? newmax : newmax / 5 + 1);
        if (add > max_allowed - newmax) {
            newmax = max_allowed;
            break;
        }
        newmax += add;
    }
    if (newmax > max_allowed) {
        newmax = max_allowed;
    }
    if (eltsize == 0 || newmax > (uint64_t)(SIZE_MAX / eltsize)) {
        *err_out = RDSI_UNSUPPORTED_ERR;
        return array;
    }
    void *new_array = realloc(array, (size_t)(newmax * eltsize));
    if (!new_array) {
        *err_out = RDSI_MEM_ERR;
        return array;
    }
    *newmax_out = newmax;
    *err_out = RDSI_SUCCESS;
    return new_array;
}

bool rdsi_valid_idx_0base(uint32_t idx, uint32_t n) {
    return idx != RDSI_NO_IDX && idx < n;
}

bool rdsi_valid_idx_1base(uint32_t idx, uint32_t n) {
    return idx != RDSI_NO_IDX && idx > 0 && idx <= n;
}

bool rdsi_valid_pool_slice(offset pool_off, int32_t nbytes,
                           int64_t pool_nbytes) {
    if (pool_off == UINT64_MAX || nbytes < 0 || pool_nbytes < 0)
        return false;
    uint64_t pool_sz = (uint64_t)pool_nbytes;
    return pool_off <= pool_sz && (uint64_t)nbytes <= pool_sz - pool_off;
}

rdsi_pool_slice_t rdsi_lookup_attr_name(const rdsi_index_t *index,
                                        uint32_t elt_idx) {
    rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
    rdsi_ref_row_t tag_ref =
        index->ref_table.ref_table[elt_row.attr_tag_ref_idx - 1];
    if (tag_ref.str_pool_offset == UINT64_MAX || tag_ref.str_nbytes <= 0)
        return (rdsi_pool_slice_t){NULL, 0};
    return (rdsi_pool_slice_t){
        (const char *)(index->string_pool.pool + tag_ref.str_pool_offset),
        tag_ref.str_nbytes};
}

rdsi_pool_slice_t rdsi_lookup_elt_name(const rdsi_index_t *index,
                                       uint32_t elt_idx,
                                       uint32_t *dup_pos_out) {
    if (dup_pos_out) *dup_pos_out = 0;
    rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
    rdsi_elt_row_t parent_row = index->elt_table.elt_table[elt_row.parent_idx];
    if (parent_row.first_names_idx == RDSI_NO_IDX)
        return (rdsi_pool_slice_t){NULL, 0};
    uint32_t name_idx =
        parent_row.first_names_idx + (elt_idx - parent_row.first_elt_idx);
    rdsi_name_row_t name_row = index->name_table.name_table[name_idx];
    if (name_row.str_offset == UINT64_MAX || name_row.str_nbytes <= 0)
        return (rdsi_pool_slice_t){NULL, 0};
    if (dup_pos_out) *dup_pos_out = name_row.dup_name_pos;
    return (rdsi_pool_slice_t){
        (const char *)(index->string_pool.pool + name_row.str_offset),
        name_row.str_nbytes};
}

const rdsi_name_row_t *rdsi_lookup_elt_class(const rdsi_index_t *index,
                                             uint32_t elt_idx,
                                             uint32_t *n_out) {
    if (n_out) *n_out = 0;
    if (index->class_ref_idx == RDSI_NO_IDX) return NULL;
    rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
    if (elt_row.n_attrib == 0)
        return NULL;
    for (uint32_t k = 0; k < elt_row.n_attrib; k++) {
        rdsi_elt_row_t attr_row =
            index->elt_table.elt_table[elt_row.first_attr_elt_idx + k];
        if (attr_row.attr_tag_ref_idx != index->class_ref_idx)
            continue;
        if (RDS_SXPTYPE(attr_row.packed_flags) != STRSXP ||
            attr_row.first_class_idx == RDSI_NO_IDX || attr_row.length <= 0)
            return NULL;
        if (n_out) *n_out = (uint32_t)attr_row.length;
        return index->class_table.name_table + attr_row.first_class_idx;
    }
    return NULL;
}


static rdsi_return_t close_bz2(void *rdsi_in) {
    bz2_stream_t *bz = (bz2_stream_t *)((rdsi_input_t *)rdsi_in)->stream;
    rdsi_block_cache_free(&bz->base);
    free(bz->synbuf);
    return RDSI_SUCCESS;
}

#define VAL_FAIL(...) do { \
    if (err_msg && err_msg_size > 0) snprintf(err_msg, err_msg_size, __VA_ARGS__); \
    return RDSI_FORMAT_ERR; \
} while (0)

static rdsi_return_t validate_elt_and_name_tables(const rdsi_index_t *index,
                                                  offset max_voffset,
                                                  uint8_t *elt_seen,
                                                  uint8_t *name_seen,
                                                  char *err_msg,
                                                  size_t err_msg_size) {
    uint32_t n_elts = index->elt_table.extent.n_used;
    uint32_t n_names = index->name_table.extent.n_used;
    uint32_t n_classes = index->class_table.extent.n_used;
    elt_seen[0] = 1; /* root is owned by tree root */

    for (uint32_t i = 0; i < n_elts; i++) {
        const rdsi_elt_row_t *r = &index->elt_table.elt_table[i];

        if (r->start_voffset < index->header.data_start_voffset ||
            r->start_voffset > r->body_end_voffset ||
            r->body_end_voffset > max_voffset) {
            VAL_FAIL("elt[%u] invalid payload voff [%" PRIu64 ", %" PRIu64 ") for [%" PRIu64 ", %" PRIu64 "]",
                     i, r->start_voffset, r->body_end_voffset,
                     index->header.data_start_voffset, max_voffset);
        }

        if (r->attrib_end_voffset != UINT64_MAX) {
            if (r->attrib_end_voffset < index->header.data_start_voffset ||
                r->attrib_end_voffset > max_voffset) {
                VAL_FAIL("elt[%u] invalid attrib_end_voffset %" PRIu64,
                         i, r->attrib_end_voffset);
            }
        }
        uint32_t sxp = RDS_SXPTYPE(r->packed_flags);
        bool is_vec = (sxp == LGLSXP || sxp == INTSXP || sxp == REALSXP ||
                       sxp == CPLXSXP || sxp == STRSXP || sxp == RAWSXP ||
                       sxp == VECSXP || sxp == EXPRSXP);
        if (is_vec && RDS_HASATTR(r->packed_flags) &&
            (r->attrib_end_voffset == UINT64_MAX ||
             r->attrib_end_voffset <= r->body_end_voffset)) {
            VAL_FAIL("elt[%u] vector with HASATTR has invalid attrib_end_voffset %" PRIu64,
                     i, r->attrib_end_voffset);
        }

        if (i == 0) {
            if (r->parent_idx != RDSI_NO_IDX) {
                VAL_FAIL("root elt[0] has parent_idx=%u", r->parent_idx);
            }
        } else {
            if (!rdsi_valid_idx_0base(r->parent_idx, n_elts) || r->parent_idx == i) {
                VAL_FAIL("elt[%u] invalid parent_idx=%u (n_elts=%u)",
                         i, r->parent_idx, n_elts);
            }
        }

        if (r->n_kids > 0) {
            if (r->first_elt_idx == RDSI_NO_IDX ||
                (uint64_t)r->first_elt_idx + r->n_kids > n_elts) {
                VAL_FAIL("elt[%u] kids [%u, +%u) exceed n_elts=%u",
                         i, r->first_elt_idx, r->n_kids, n_elts);
            }
            offset prev_end = r->start_voffset;
            for (uint32_t k = 0; k < r->n_kids; k++) {
                uint32_t kid_idx = r->first_elt_idx + k;
                const rdsi_elt_row_t *kid = &index->elt_table.elt_table[kid_idx];
                if (kid->parent_idx != i) {
                    VAL_FAIL("elt[%u] kid[%u]=elt[%u] has parent_idx=%u != %u",
                             i, k, kid_idx, kid->parent_idx, i);
                }
                if (kid->attr_tag_ref_idx != RDSI_NO_IDX) {
                    VAL_FAIL("elt[%u] kid[%u]=elt[%u] has non-empty attr_tag_ref_idx=%u",
                             i, k, kid_idx, kid->attr_tag_ref_idx);
                }
                if (elt_seen[kid_idx]) {
                    VAL_FAIL("elt[%u] claimed more than once (overlap in elt_table)", kid_idx);
                }
                elt_seen[kid_idx] = 1;
                if (kid->start_voffset < prev_end ||
                    kid->body_end_voffset > r->body_end_voffset) {
                    VAL_FAIL("elt[%u] kid[%u]=elt[%u] voff [%" PRIu64 ", %" PRIu64 ") not monotonic within [%" PRIu64 ", %" PRIu64 ")",
                             i, k, kid_idx, kid->start_voffset, kid->body_end_voffset,
                             prev_end, r->body_end_voffset);
                }
                prev_end = (kid->attrib_end_voffset != UINT64_MAX &&
                            kid->attrib_end_voffset > kid->body_end_voffset)
                           ? kid->attrib_end_voffset
                           : kid->body_end_voffset;
            }
        } else if (r->first_elt_idx != RDSI_NO_IDX) {
            VAL_FAIL("elt[%u] n_kids=0 but first_elt_idx=%u", i, r->first_elt_idx);
        }

        if (r->n_attrib > 0) {
            if (r->first_attr_elt_idx == RDSI_NO_IDX ||
                (uint64_t)r->first_attr_elt_idx + r->n_attrib > n_elts) {
                VAL_FAIL("elt[%u] attrs [%u, +%u) exceed n_elts=%u",
                         i, r->first_attr_elt_idx, r->n_attrib, n_elts);
            }
            for (uint32_t k = 0; k < r->n_attrib; k++) {
                uint32_t attr_idx = r->first_attr_elt_idx + k;
                if (index->elt_table.elt_table[attr_idx].parent_idx != i) {
                    VAL_FAIL("elt[%u] attr[%u]=elt[%u] has parent_idx=%u != %u",
                             i, k, attr_idx,
                             index->elt_table.elt_table[attr_idx].parent_idx, i);
                }
                if (elt_seen[attr_idx]) {
                    VAL_FAIL("elt[%u] claimed more than once (overlap in elt_table)", attr_idx);
                }
                elt_seen[attr_idx] = 1;
            }
        } else if (r->first_attr_elt_idx != RDSI_NO_IDX) {
            VAL_FAIL("elt[%u] n_attrib=0 but first_attr_elt_idx=%u",
                     i, r->first_attr_elt_idx);
        }

        bool is_class_attr = (index->class_ref_idx != RDSI_NO_IDX &&
                              r->attr_tag_ref_idx == index->class_ref_idx &&
                              RDS_SXPTYPE(r->packed_flags) == STRSXP);
        if (is_class_attr) {
            if (r->first_class_idx != RDSI_NO_IDX) {
                if (r->length < 0 ||
                    (uint64_t)r->first_class_idx + (uint64_t)r->length > n_classes) {
                    VAL_FAIL("elt[%u] class [%u, +%" PRId64 ") exceed n_classes=%u",
                             i, r->first_class_idx, r->length, n_classes);
                }
            }
        } else if (r->first_names_idx != RDSI_NO_IDX) {
            if (r->n_kids == 0 ||
                (uint64_t)r->first_names_idx + r->n_kids > n_names) {
                VAL_FAIL("elt[%u] names [%u, +%u) exceed n_names=%u",
                         i, r->first_names_idx, r->n_kids, n_names);
            }
            for (uint32_t k = 0; k < r->n_kids; k++) {
                uint32_t nm_idx = r->first_names_idx + k;
                if (name_seen[nm_idx]) {
                    VAL_FAIL("name[%u] claimed more than once (overlap in name_table)", nm_idx);
                }
                name_seen[nm_idx] = 1;
            }
        }

        if (r->attr_tag_ref_idx != RDSI_NO_IDX) {
            if (!rdsi_valid_idx_1base(r->attr_tag_ref_idx, index->ref_table.extent.n_used)) {
                VAL_FAIL("elt[%u] attr_tag_ref_idx=%u out of range (n_refs=%u)",
                         i, r->attr_tag_ref_idx, index->ref_table.extent.n_used);
            }
            if (index->ref_table.ref_table[r->attr_tag_ref_idx - 1].ref_kind != SYMSXP) {
                VAL_FAIL("elt[%u] attr_tag_ref_idx=%u does not refer to SYMSXP",
                         i, r->attr_tag_ref_idx);
            }
        }
    }

    for (uint32_t i = 0; i < n_elts; i++) {
        if (!elt_seen[i]) {
            VAL_FAIL("orphan elt[%u] not covered by any parent's contiguous block", i);
        }
    }
    for (uint32_t i = 0; i < n_names; i++) {
        if (!name_seen[i]) {
            VAL_FAIL("orphan name[%u] not covered by any container's names block", i);
        }
    }
    return RDSI_SUCCESS;
}

rdsi_return_t rdsi_validate_index(const rdsi_index_t *index, offset max_voffset,
                                  char *err_msg, size_t err_msg_size) {
    if (!index) VAL_FAIL("index is NULL");
    if (index->first_error.err_code != RDSI_SUCCESS) {
        VAL_FAIL("index has non-zero first_error (%d: %s)",
                 (int)index->first_error.err_code, index->first_error.msg);
    }
    if (index->elt_table.extent.n_used == 0 ||
        index->elt_table.extent.n_used > index->elt_table.extent.n_alloc ||
        !index->elt_table.elt_table) {
        VAL_FAIL("invalid elt_table counts: n_elts=%" PRIu32 " max=%" PRIu32,
                 index->elt_table.extent.n_used, index->elt_table.extent.n_alloc);
    }
    if (index->ref_table.extent.n_used > index->ref_table.extent.n_alloc) {
        VAL_FAIL("invalid ref_table counts: n_refs=%" PRIu32 " max=%" PRIu32,
                 index->ref_table.extent.n_used, index->ref_table.extent.n_alloc);
    }
    if (index->ref_event_table.extent.n_used > index->ref_event_table.extent.n_alloc) {
        VAL_FAIL("invalid ref_event_table counts: n_events=%" PRIu32 " max=%" PRIu32,
                 index->ref_event_table.extent.n_used, index->ref_event_table.extent.n_alloc);
    }
    if (index->name_table.extent.n_used > index->name_table.extent.n_alloc) {
        VAL_FAIL("invalid name_table counts: n_names=%" PRIu32 " max=%" PRIu32,
                 index->name_table.extent.n_used, index->name_table.extent.n_alloc);
    }
    if (index->class_table.extent.n_used > index->class_table.extent.n_alloc) {
        VAL_FAIL("invalid class_table counts: n_classes=%" PRIu32 " max=%" PRIu32,
                 index->class_table.extent.n_used, index->class_table.extent.n_alloc);
    }
    if (index->string_pool.pool_nbytes < 0 ||
        index->string_pool.pool_nbytes > index->string_pool.max_pool_nbytes) {
        VAL_FAIL("invalid string_pool counts: nbytes=%" PRId64 " max=%" PRId64,
                 index->string_pool.pool_nbytes, index->string_pool.max_pool_nbytes);
    }
    if (index->seek_table.n_seek_rows > index->seek_table.max_n_seek_rows ||
        (index->seek_table.n_seek_rows > 0 && !index->seek_table.seek_data)) {
        VAL_FAIL("invalid seek_table counts: n_rows=%" PRIu64 " max=%" PRIu64,
                 index->seek_table.n_seek_rows, index->seek_table.max_n_seek_rows);
    }

    if (max_voffset == 0) {
        if (index->header.seek_mode == raw) {
            max_voffset = index->header.target_size;
        } else {
            const rdsi_elt_row_t *root = &index->elt_table.elt_table[0];
            max_voffset = (root->attrib_end_voffset != UINT64_MAX &&
                           root->attrib_end_voffset > root->body_end_voffset)
                          ? root->attrib_end_voffset
                          : root->body_end_voffset;
        }
    } else if (index->header.seek_mode == raw &&
               index->header.target_size != max_voffset) {
        VAL_FAIL("header.target_size %" PRIu64 " != max_voffset %" PRIu64,
                 index->header.target_size, max_voffset);
    }

    if (index->header.data_start_voffset > max_voffset) {
        VAL_FAIL("data_start_voffset %" PRIu64 " > max_voffset %" PRIu64,
                 index->header.data_start_voffset, max_voffset);
    }
    uint64_t expected_hdr_len = index->header.data_start_voffset -
                                (index->header.serial_type == rda ? 5u : 0u);
    if (!index->header.raw_header ||
        index->header.raw_header_nbytes != expected_hdr_len ||
        index->header.raw_header_nbytes < 14 ||
        index->header.raw_header[0] != (uint8_t)index->header.serial_mode ||
        index->header.raw_header[1] != '\n') {
        VAL_FAIL("invalid raw_header (nbytes=%" PRIu32 ", expected=%" PRIu64 ")",
                 index->header.raw_header_nbytes, expected_hdr_len);
    }

    if (index->names_ref_idx != RDSI_NO_IDX) {
        if (!rdsi_valid_idx_1base(index->names_ref_idx, index->ref_table.extent.n_used)) {
            VAL_FAIL("names_ref_idx %" PRIu32 " out of range (n_refs=%" PRIu32 ")",
                     index->names_ref_idx, index->ref_table.extent.n_used);
        }
        if (index->ref_table.ref_table[index->names_ref_idx - 1].ref_kind != SYMSXP) {
            VAL_FAIL("names_ref_idx %" PRIu32 " does not point to SYMSXP",
                     index->names_ref_idx);
        }
    }
    if (index->class_ref_idx != RDSI_NO_IDX) {
        if (!rdsi_valid_idx_1base(index->class_ref_idx, index->ref_table.extent.n_used)) {
            VAL_FAIL("class_ref_idx %" PRIu32 " out of range (n_refs=%" PRIu32 ")",
                     index->class_ref_idx, index->ref_table.extent.n_used);
        }
        if (index->ref_table.ref_table[index->class_ref_idx - 1].ref_kind != SYMSXP) {
            VAL_FAIL("class_ref_idx %" PRIu32 " does not point to SYMSXP",
                     index->class_ref_idx);
        }
    }

    int64_t pool_nbytes = index->string_pool.pool_nbytes;

    for (uint32_t i = 0; i < index->ref_table.extent.n_used; i++) {
        const rdsi_ref_row_t *rf = &index->ref_table.ref_table[i];
        if (rf->ref_voffset < index->header.data_start_voffset || rf->ref_voffset >= max_voffset) {
            VAL_FAIL("ref[%u].ref_voffset=%" PRIu64 " out of bounds [%" PRIu64 ", %" PRIu64 ")",
                     i, rf->ref_voffset, index->header.data_start_voffset, max_voffset);
        }
        if (rf->ref_end_voffset <= rf->ref_voffset || rf->ref_end_voffset > max_voffset) {
            VAL_FAIL("ref[%u].ref_end_voffset=%" PRIu64 " invalid for ref_voffset=%" PRIu64 " (max=%" PRIu64 ")",
                     i, rf->ref_end_voffset, rf->ref_voffset, max_voffset);
        }
        if (rf->str_pool_offset != UINT64_MAX) {
            if (!rdsi_valid_pool_slice(rf->str_pool_offset, rf->str_nbytes, pool_nbytes)) {
                VAL_FAIL("ref[%u] string [%" PRIu64 ", +%" PRId32 ") exceeds pool %" PRId64,
                         i, rf->str_pool_offset, rf->str_nbytes, pool_nbytes);
            }
        }
        if (rf->ref_kind == SYMSXP && rf->str_nbytes < 0) {
            VAL_FAIL("ref[%u] SYMSXP has negative str_nbytes %" PRId32, i, rf->str_nbytes);
        }
    }

    uint32_t n_def_events = 0;
    for (uint32_t i = 0; i < index->ref_event_table.extent.n_used; i++) {
        const rdsi_ref_event_t *ev = &index->ref_event_table.events[i];
        if (ev->voffset < index->header.data_start_voffset || ev->voffset >= max_voffset) {
            VAL_FAIL("ref_event[%u].voffset=%" PRIu64 " out of bounds", i, ev->voffset);
        }
        if (i > 0 && ev->voffset <= index->ref_event_table.events[i - 1].voffset) {
            VAL_FAIL("ref_event[%u].voffset=%" PRIu64 " not strictly increasing (prev=%" PRIu64 ")",
                     i, ev->voffset, index->ref_event_table.events[i - 1].voffset);
        }
        if (!rdsi_valid_idx_1base(ev->ref_idx, index->ref_table.extent.n_used)) {
            VAL_FAIL("ref_event[%u].ref_idx=%u out of range (n_refs=%u)",
                     i, ev->ref_idx, index->ref_table.extent.n_used);
        }
        const rdsi_ref_row_t *rf = &index->ref_table.ref_table[ev->ref_idx - 1];
        if (ev->is_def == 1) {
            if (ev->nbytes != 0 || ev->voffset != rf->ref_voffset) {
                VAL_FAIL("ref_event[%u] def mismatch (voff=%" PRIu64 ", ref_voff=%" PRIu64 ", nbytes=%u)",
                         i, ev->voffset, rf->ref_voffset, ev->nbytes);
            }
            n_def_events++;
        } else if (ev->is_def == 0) {
            if ((ev->nbytes != 4 && ev->nbytes != 8) || ev->voffset + ev->nbytes > max_voffset) {
                VAL_FAIL("ref_event[%u] invalid REFSXP nbytes=%u at voff=%" PRIu64,
                         i, ev->nbytes, ev->voffset);
            }
            if (ev->voffset <= rf->ref_voffset) {
                VAL_FAIL("ref_event[%u] REFSXP at %" PRIu64 " precedes def at %" PRIu64,
                         i, ev->voffset, rf->ref_voffset);
            }
        } else {
            VAL_FAIL("ref_event[%u] invalid is_def=%u", i, ev->is_def);
        }
    }
    if (n_def_events != index->ref_table.extent.n_used) {
        VAL_FAIL("ref_event_table has %u def events, expected n_refs=%u",
                 n_def_events, index->ref_table.extent.n_used);
    }

    for (uint32_t i = 0; i < index->name_table.extent.n_used; i++) {
        const rdsi_name_row_t *nm = &index->name_table.name_table[i];
        if (nm->str_offset != UINT64_MAX) {
            if (!rdsi_valid_pool_slice(nm->str_offset, nm->str_nbytes, pool_nbytes)) {
                VAL_FAIL("name[%u] string [%" PRIu64 ", +%" PRId32 ") exceeds pool %" PRId64,
                         i, nm->str_offset, nm->str_nbytes, pool_nbytes);
            }
        } else if (nm->str_nbytes != 0) {
            VAL_FAIL("name[%u] has UINT64_MAX offset with non-zero len %" PRId32,
                     i, nm->str_nbytes);
        }
    }

    for (uint32_t i = 0; i < index->class_table.extent.n_used; i++) {
        const rdsi_name_row_t *cl = &index->class_table.name_table[i];
        if (cl->str_offset != UINT64_MAX) {
            if (!rdsi_valid_pool_slice(cl->str_offset, cl->str_nbytes, pool_nbytes)) {
                VAL_FAIL("class[%u] string [%" PRIu64 ", +%" PRId32 ") exceeds pool %" PRId64,
                         i, cl->str_offset, cl->str_nbytes, pool_nbytes);
            }
        } else if (cl->str_nbytes > 0) {
            VAL_FAIL("class[%u] has UINT64_MAX offset with positive len %" PRId32,
                     i, cl->str_nbytes);
        }
    }

    const rdsi_seek_table_t *sreg = &index->strsxp_lookup.strsxp_registry;
    const rdsi_seek_table_t *schk = &index->strsxp_lookup.charsxp_chkpts;
    if ((sreg->n_seek_rows > 0 && (!sreg->seek_data || sreg->seek_row_bytes != sizeof(strsxp_lookup_t))) ||
        (schk->n_seek_rows > 0 && (!schk->seek_data || schk->seek_row_bytes != sizeof(charsxp_lookup_t)))) {
        VAL_FAIL("invalid strsxp_lookup table metadata");
    }
    const strsxp_lookup_t *sreg_rows = (const strsxp_lookup_t *)sreg->seek_data;
    for (offset i = 0; i < sreg->n_seek_rows; i++) {
        if (sreg_rows[i].voffset >= max_voffset || sreg_rows[i].pos_in_strsxp > schk->n_seek_rows) {
            VAL_FAIL("strsxp_registry[%" PRIu64 "] out of bounds", i);
        }
        if (i > 0 && (sreg_rows[i].voffset <= sreg_rows[i - 1].voffset ||
                      sreg_rows[i].pos_in_strsxp < sreg_rows[i - 1].pos_in_strsxp)) {
            VAL_FAIL("strsxp_registry[%" PRIu64 "] not sorted", i);
        }
    }
    const charsxp_lookup_t *schk_rows = (const charsxp_lookup_t *)schk->seek_data;
    for (offset i = 0; i < schk->n_seek_rows; i++) {
        if (schk_rows[i].voffset >= max_voffset) {
            VAL_FAIL("charsxp_chkpts[%" PRIu64 "] voffset out of bounds", i);
        }
    }

    uint32_t n_elts = index->elt_table.extent.n_used;
    uint32_t n_names = index->name_table.extent.n_used;
    uint8_t *elt_seen = calloc(n_elts, 1);
    uint8_t *name_seen = n_names ? calloc(n_names, 1) : NULL;
    if (!elt_seen || (n_names && !name_seen)) {
        free(elt_seen);
        free(name_seen);
        if (err_msg && err_msg_size > 0) snprintf(err_msg, err_msg_size, "validator OOM");
        return RDSI_MEM_ERR;
    }

    rdsi_return_t rc = validate_elt_and_name_tables(index, max_voffset, elt_seen,
                                                    name_seen, err_msg, err_msg_size);
    free(elt_seen);
    free(name_seen);
    return rc;
}
#undef VAL_FAIL
