#include "indexrds.h"
#include <sys/stat.h>

static const rdsi_elt_row_t RDSI_EMPTY_ELT_ROW = {
    .payload_start_voffset = UINT64_MAX,
    .payload_end_voffset   = UINT64_MAX,
    .attrib_start_voffset  = UINT64_MAX,
    .attrib_end_voffset    = UINT64_MAX,
    .first_elt_voffset     = UINT64_MAX,
    .first_attr_elt_idx    = RDSI_NO_IDX,
    .attr_tag_ref_idx      = RDSI_NO_IDX,
    .first_names_idx       = RDSI_NO_IDX,
    .first_elt_idx         = RDSI_NO_IDX,
    .ref_row_idx           = RDSI_NO_IDX,
    .parent_idx            = RDSI_NO_IDX,
};

static const rdsi_ref_row_t RDSI_EMPTY_REF_ROW = {
    .str_pool_offset = UINT64_MAX,
    .ref_voffset     = UINT64_MAX,
    .ref_end_voffset = UINT64_MAX,
    .str_nbytes      = -1,
    .ref_index       = RDSI_NO_IDX,
};

static int close_zran(void *rdsi_in);
static int close_bgzf(void *rdsi_in);
static int close_raw(void *rdsi_in);
static int get_file_fingerprint(rdsi_input_t *stream, rdsi_index_t *index);
static rdsi_return_t ref_event_add(rdsi_index_t *index, offset voffset, uint32_t ref_idx, uint8_t nbytes, uint8_t is_def);
static uint32_t ref_row_add(rdsi_index_t *index, rdsi_ref_row_t *new_row);
static uint32_t elt_reserve_rows(rdsi_index_t *index, uint64_t nrows, uint32_t curstart);
static rdsi_return_t elt_row_add(rdsi_index_t *index, rdsi_elt_row_t *newrow, uint32_t idx);
static rdsi_return_t read_attribs(rdsi_input_t *stream, rdsi_index_t *index, bool capture_names, uint32_t *name_idx_out, bool index_attrs, uint32_t parent_idx, uint32_t *first_attr_idx_out, uint32_t *n_attrs_out);
static int read_item(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, uint32_t parent_idx, bool skip);
static int read_item_content(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, uint32_t parent_idx, bool skip, offset start_voffset, uint32_t packed_flags, rdsi_elt_row_t *row_out);
static rdsi_return_t read_bc1( rdsi_input_t *stream, rdsi_index_t *index);
static rdsi_return_t read_bclang( rdsi_input_t *stream, rdsi_index_t *index, int32_t type);
static offset read_raw(void *rdsi_in, void *buf, uint64_t n);
static int skip_raw(void *rdsi_in, uint64_t n);
static int seek_raw(void *rdsi_in, offset pos);
static offset position_raw(void *rdsi_in);
static int read_i32_raw(rdsi_input_t *stream, int32_t *out, uint8_t raw_out[4]);
static rdsi_return_t read_header_rdsi(rdsi_input_t *stream, rdsi_index_t *index);

rdsi_input_t * create_rdsi_stream(const char *filename, seek_mode_t file_type) {
    if (!filename) return NULL;
    size_t fname_len = strlen(filename);
    if (fname_len < 4) return NULL; // fix this somehow later

    rdsi_input_t *stream = calloc(1, sizeof(rdsi_input_t));
    if (!stream) return NULL;
    FILE *fp = fopen(filename, "rb");
    if (!fp) {
        free(stream);
        return NULL;
    }
    stream->filename = malloc(fname_len + 1);
    if (!stream->filename) {
        fclose(fp);
        free(stream);
        return NULL;
    }
    memcpy(stream->filename, filename, fname_len + 1);
    const char *ext = filename + fname_len - 4; // loooking for .rds
    if (strcmp(ext, ".rds") == 0) {
        stream->file_type = rds;
    } else { // assume anything thats not an rds is an rda
        stream->file_type = rda;
    }
    stream->mode = file_type;
    switch (file_type) {
        case raw: {
            stream->stream = (void*)fp;
            stream->read = &read_raw;
            stream->skip = &skip_raw;
            stream->seek = &seek_raw;
            stream->position = &position_raw;
            stream->close = &close_raw;
            break;
        }
        case zran: {
            zran_stream_t *zstream = calloc(1, sizeof(zran_stream_t));
            if (!zstream) {
                free(stream->filename);
                free(stream);
                fclose(fp);
                return NULL;
            }
            zstream->fp = fp;
            if (inflateInit2(&(zstream->strm), 47) != Z_OK) {
                fclose(fp);
                free(zstream);
                free(stream->filename);
                free(stream);
                return NULL;
            }
            stream->stream = (void*)zstream;
            stream->close = &close_zran;
            break;
        }
        case bgzf: { //not implemented yet
            fclose(fp);
            free(stream->filename);
            free(stream);
            return NULL;
            break;
        }
        default: {
            fclose(fp);
            free(stream->filename);
            free(stream);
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
    free(stream->filename);
    free(stream);
    return;
}

static int close_zran(void *rdsi_in) {
    zran_stream_t *zstream = (zran_stream_t*)((rdsi_input_t*)rdsi_in)->stream;
    inflateEnd(&(zstream->strm));
    fclose(zstream->fp);
    free(zstream);
    return 0;
}

static int close_raw(void *rdsi_in) {
    FILE *fp = (FILE*)((rdsi_input_t*)rdsi_in)->stream;
    fclose(fp);
    return 0;
}

//not implemented yet
static int close_bgzf(void *rdsi_in) {
    return 0;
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
        case bgzf:
            seek_size = 16;
            break;
    }
    rdsi_index_t *index = calloc(1, sizeof(rdsi_index_t));
    if (!index) return NULL;
    index->names_ref_idx = RDSI_NO_IDX;
    if (stream->filename) {
        size_t flen = strlen(stream->filename);
        index->filename = malloc(flen + 1);
        if (!index->filename) {
            free_rdsi_index(index);
            return NULL;
        }
        memcpy(index->filename, stream->filename, flen + 1);
    }
    index->elt_table.elt_table = calloc(64, sizeof(rdsi_elt_row_t));
    if (!index->elt_table.elt_table) {
        free_rdsi_index(index);
        return NULL;
    }
    index->elt_table.max_n_elts = 64;
    index->elt_table.n_elts = 0;

    index->name_table.name_table = calloc(16, sizeof(rdsi_name_row_t));
    if (!index->name_table.name_table) {
        free_rdsi_index(index);
        return NULL;
    }
    index->name_table.max_n_names = 16;
    index->name_table.n_names = 0;

    index->ref_table.ref_table = calloc(16, sizeof(rdsi_ref_row_t));
    if (!index->ref_table.ref_table) {
        free_rdsi_index(index);
        return NULL;
    }
    index->ref_table.max_n_refs = 16;
    index->ref_table.n_refs = 0;

    index->ref_event_table.events = calloc(16, sizeof(rdsi_ref_event_t));
    if (!index->ref_event_table.events) {
        free_rdsi_index(index);
        return NULL;
    }
    index->ref_event_table.max_n_events = 16;
    index->ref_event_table.n_events = 0;

    if (seek_size) {
      index->seek_table.seek_data = calloc(1, seek_size);
      if (!index->seek_table.seek_data) {
        free_rdsi_index(index);
        return NULL;
      }
      index->seek_table.max_n_seek_rows = 1;
      index->seek_table.n_seek_rows = 0;
    }
    index->string_pool.pool = calloc(1024, sizeof(char));
    if (!index->string_pool.pool) {
        free_rdsi_index(index);
        return NULL;
    }
    index->string_pool.max_pool_nbytes = 1024;
    index->string_pool.pool_nbytes = 0;
    rdsi_return_t ret_code = read_header_rdsi(stream, index);
    if (ret_code != RDSI_SUCCESS) return index;
    // 
    uint32_t elt_index = elt_reserve_rows(index, 1, RDSI_NO_IDX);
    if (elt_index == RDSI_NO_IDX) {
        rdsi_ok_or_fail(stream->position(stream), index, RDSI_MEM_ERR, "Indexing Failure - failed to reserve first element row");
        return index;
    }
    // begin parsing contents. records first error on index so 
    // we unconditionally return index after this
    read_item(stream, index, elt_index, RDSI_NO_IDX, false);
    return index;
}

void free_rdsi_index(rdsi_index_t *index) {
    if (!index) return;
    free(index->elt_table.elt_table);
    rdsi_pool_free(&index->string_pool);
    free(index->name_table.name_table);
    free(index->ref_table.ref_table);
    free(index->ref_event_table.events);
    free(index->seek_table.seek_data);
    free(index->header.encod_str);
    free(index->header.raw_header);
    free(index->filename);
    free(index);
    return;
}

int write_rdsi_index(const char *filename, const rdsi_index_t *index) {
    return 0;
}

static rdsi_return_t read_header_rdsi(rdsi_input_t *stream, rdsi_index_t *index) {
    offset tmppos;
    uint8_t hdr_prefix[18];
    uint32_t prefix_len = 14;
    if (stream->file_type == rda) {
        tmppos = stream->position(stream);
        if (stream->read(stream, &(index->header.magic), 5) != 5)
            return rdsi_ok_or_fail(tmppos, index, RDSI_READ_ERR, "Read Failure - RDA magic");
    } // else leave magic zeroed out, file starts with rds header
    char buff[2];
    tmppos = stream->position(stream);
    if (stream->read(stream, &buff, 2) != 2)
        return rdsi_ok_or_fail(tmppos, index, RDSI_READ_ERR, "Read Failure - serialization mode header");
    if (buff[1] != '\n')
        return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Format Failure - missing newline after serialization mode");
    if (buff[0] != 'X' && buff[0] != 'B')
        return rdsi_ok_or_fail(tmppos, index, RDSI_UNSUPPORTED_ERR, "Unsupported serialization mode (only X and B supported)");
    hdr_prefix[0] = (uint8_t)buff[0];
    hdr_prefix[1] = (uint8_t)buff[1];
    stream->serial_mode = (serial_mode_t)buff[0];
    index->header.serial_mode = stream->serial_mode;
    RDSI_OK_OR_RET(tmppos, stream, index, read_i32_raw(stream, &(index->header.serial_format_vers), hdr_prefix + 2), "Read Failure - serial format version");
    RDSI_OK_OR_RET(tmppos, stream, index, read_i32_raw(stream, &(index->header.format_write_vers), hdr_prefix + 6), "Read Failure - format writer version");
    RDSI_OK_OR_RET(tmppos, stream, index, read_i32_raw(stream, &(index->header.min_read_vers), hdr_prefix + 10), "Read Failure - minimum read version");
    if (index->header.serial_format_vers >= 3) {
        RDSI_OK_OR_RET(tmppos, stream, index, read_i32_raw(stream, &(index->header.encod_str_bytes), hdr_prefix + 14), "Read Failure - encoded string bytes");
        prefix_len = 18;
        if (index->header.encod_str_bytes < 0)
            return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Format Failure - negative encoding string length");
        if (index->header.encod_str_bytes > 0) {
            tmppos = stream->position(stream);
            index->header.encod_str = calloc((size_t)index->header.encod_str_bytes + 1, sizeof(char));
            if (!index->header.encod_str)
                return rdsi_ok_or_fail(tmppos, index, RDSI_MEM_ERR, "Memory Failure - encoding string allocation");
            if (stream->read(stream, index->header.encod_str, (uint64_t)index->header.encod_str_bytes) != (offset)index->header.encod_str_bytes)
                return rdsi_ok_or_fail(tmppos, index, RDSI_READ_ERR, "Read Failure - encoding string");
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
    tmppos = stream->position(stream);
    if (get_file_fingerprint(stream, index) != 0)
        return rdsi_ok_or_fail(tmppos, index, RDSI_READ_ERR, "Read Failure - file fingerprint");
    index->header.seek_mode = stream->mode;
    index->header.serial_type = stream->file_type;
    index->header.index_version = CURRENT_INDEX_VERS;
    return RDSI_SUCCESS;
}

static int get_file_fingerprint(rdsi_input_t *stream, rdsi_index_t *index) {
    FILE *fp;
    switch(stream->mode) {
        case raw:
            fp = (FILE*)((rdsi_input_t*)stream)->stream;
            break;
        case zran:
            fp = ((zran_stream_t*)((rdsi_input_t*)stream)->stream)->fp;
            break;
        case bgzf:
            fp = (FILE*)((rdsi_input_t*)stream)->stream;
            break;
        default:
            return -1;
    }
    #ifdef _WIN32
    struct __stat64 st;
    if (_fstat64(_fileno(fp), &st) != 0) return -1;
#else
    struct stat st;
    if (fstat(fileno(fp), &st) != 0) return -1;
#endif
    index->header.target_size = st.st_size;
    index->header.target_mtime = st.st_mtime;
    return 0;
}

rdsi_return_t rdsi_check_freshness(const rdsi_index_t *index) {
    if (!index || !index->filename) return RDSI_FORMAT_ERR;
#ifdef _WIN32
    struct __stat64 st;
    if (_stat64(index->filename, &st) != 0) return RDSI_READ_ERR;
#else
    struct stat st;
    if (stat(index->filename, &st) != 0) return RDSI_READ_ERR;
#endif
    if ((uint64_t)st.st_size != index->header.target_size) {
        return RDSI_STALE_SIZE;
    }
    if ((int64_t)st.st_mtime != index->header.target_mtime) {
        return RDSI_STALE_MTIME;
    }
    return RDSI_SUCCESS;
}

static inline uint32_t decode_int32(const uint8_t b[4]) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] <<  8) |  (uint32_t)b[3];
}

static inline uint64_t decode_int64(const uint8_t b[8]) {
    return ((uint64_t)b[0] << 56) | ((uint64_t)b[1] << 48) |
           ((uint64_t)b[2] << 40) | ((uint64_t)b[3] << 32) |
           ((uint64_t)b[4] << 24) | ((uint64_t)b[5] << 16) |
           ((uint64_t)b[6] <<  8) |  (uint64_t)b[7];
}

int read_u32(rdsi_input_t *stream, uint32_t *out) {
    uint8_t b[4];
    if (stream->read(stream, b, 4) != 4) return -1;
    if (stream->serial_mode == 'X')
        *out = decode_int32(b);
    else
        memcpy(out, b, 4);
    return 0;
}

static int read_i32_raw(rdsi_input_t *stream, int32_t *out, uint8_t raw_out[4]) {
    if (stream->read(stream, raw_out, 4) != 4) return -1;
    uint32_t u32;
    if (stream->serial_mode == 'X')
        u32 = decode_int32(raw_out);
    else
        memcpy(&u32, raw_out, 4);
    *out = (int32_t)u32;
    return 0;
}

int read_i32(rdsi_input_t *stream, int32_t *out) {
    uint32_t u32;
    if (read_u32(stream, &u32) != 0) return -1;
    *out = (int32_t)u32;
    return 0;
}

int read_u64(rdsi_input_t *stream, uint64_t *out) {
    uint8_t b[8];
    if (stream->read(stream, b, 8) != 8) return -1;
    if (stream->serial_mode == 'X')
        *out = decode_int64(b);
    else
        memcpy(out, b, 8);
    return 0;
}

// then return starting offset with guarantee of newbytes free.
offset rdsi_pool_reserve(rdsi_string_pool_t *pool, int64_t newbytes) {
    if (!pool || newbytes < 0) return UINT64_MAX;
    rdsi_return_t failure = RDSI_SUCCESS;
    // grow actual block of characters to fit at least newbytes ... new btyes.
    RDSI_MAYBE_GROW(pool->pool, pool->pool_nbytes, pool->max_pool_nbytes, newbytes, 16000000, failure);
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
    offset pos = string_pool_reserve(index, nbytes);
    offset voffset = stream->position(stream);
    if (pos == UINT64_MAX) {
        rdsi_ok_or_fail(voffset, index, RDSI_MEM_ERR, "String Pool failure - Out of memory");
        return pos;
    }
    int32_t nread = stream->read(stream, index->string_pool.pool + pos, (uint64_t)nbytes);
    if (nread != nbytes) {
        // register failure in index then return UINT64_MAX
        rdsi_ok_or_fail(voffset, index, RDSI_READ_ERR, "String Pool failure - Read failed");
        return UINT64_MAX;
    }
    index->string_pool.pool_nbytes += nbytes;
    return pos;
}

// read packed_flag then calls down to read_item_content
static int read_item(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx, uint32_t parent_idx, bool skip) {
    offset tmppos; // for error handling
    uint32_t packed_flags;
    RDSI_OK_OR_RET(tmppos, stream, index, read_u32(stream, &packed_flags), "Read failure - packed flags (u32)");
    return read_item_content(stream, index, row_idx, parent_idx, skip, tmppos, packed_flags, NULL);
}

// row_idx RDSI_NO_IDX means use the first empty row. handled in elt_row_add
// takes packed_flags
static int read_item_content(rdsi_input_t *stream, rdsi_index_t *index, uint32_t row_idx,
     uint32_t parent_idx, bool skip, offset start_voffset, uint32_t packed_flags,
    rdsi_elt_row_t *row_out) { // row_out NULL means call elt_add_row, otherwise put the new row here instead
    int failure; //used throughout
    offset tmppos; // for error handling

    uint32_t ref_idx = RDSI_NO_IDX;
    rdsi_elt_row_t new_row = RDSI_EMPTY_ELT_ROW;
    rdsi_ref_row_t new_ref = RDSI_EMPTY_REF_ROW;
    int valsize; // used for atomic vectors
    char errmsgbuff[ERR_BUFF_SIZE];
    new_row.packed_flags          = packed_flags;
    new_row.parent_idx            = parent_idx;
    // IF ref will be used its voffset is the same as the elt voffset
    new_row.payload_start_voffset = start_voffset; // voffset before packed_flags
    new_ref.ref_voffset           = start_voffset;
    int32_t type = RDS_SXPTYPE(new_row.packed_flags);
    switch(type) {
        case REFSXP: {
            uint8_t ref_nbytes = 4;
            if (RDS_REF_IDX(new_row.packed_flags) != 0) {
                new_row.ref_row_idx = RDS_REF_IDX(new_row.packed_flags);
            } else {
                uint32_t tmp;
                tmppos = stream->position(stream);
                failure = read_u32(stream, &tmp);
                if (failure) {
                    return rdsi_ok_or_fail(tmppos, index, RDSI_READ_ERR, "Read failure - u32");
                } else if (tmp == 0) {
                    return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - ref idx 0");
                }
                new_row.ref_row_idx = tmp;
                ref_nbytes = 8;
            }
            if (new_row.ref_row_idx > index->ref_table.n_refs)
                return rdsi_ok_or_fail(start_voffset, index, RDSI_FORMAT_ERR, "Bad Format - REFSXP index out of range");
            new_row.payload_end_voffset = stream->position(stream);
            if (new_row.payload_end_voffset != start_voffset + ref_nbytes)
                return rdsi_ok_or_fail(start_voffset, index, RDSI_READ_ERR, "Read failure - unexpected stream position after REFSXP");
            failure = rdsi_ok_or_fail(start_voffset, index,
                                      ref_event_add(index, start_voffset, new_row.ref_row_idx, ref_nbytes, 0),
                                      "Index Failure - Failed to add REFSXP event");
            if (failure) return failure;
            break;
        }
        // these go into the reference table
        case SYMSXP: {
            uint32_t char_flags;
            offset str_offset = UINT64_MAX;
            tmppos = stream->position(stream);
            failure = rdsi_ok_or_fail(tmppos, index, read_u32(stream, &char_flags), "Read failure u32");
            // bad data stream
            if (failure) {
                return failure;
            } else if (RDS_SXPTYPE(char_flags) != CHARSXP) {
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Bad Format - Expected CHARSXP got %d", RDS_SXPTYPE(char_flags));
                return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, errmsgbuff);
            }
            int32_t real_len;
            // len read as a u32 but convert to int32_t is the next step
            RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &real_len), "Read failure i32");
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
            new_ref.str_nbytes = (int64_t)real_len;
            new_ref.ref_kind = SYMSXP;
            ref_idx = ref_row_add(index, &new_ref);
            if (ref_idx == RDSI_NO_IDX) {
              snprintf(errmsgbuff, sizeof(errmsgbuff),
                       "Index Failure - Failed to add row %llu to ref table",
                       (unsigned long long)index->ref_table.n_refs);
              return rdsi_ok_or_fail(tmppos, index, RDSI_MEM_ERR, errmsgbuff);
            }
            if (str_offset != UINT64_MAX && real_len == 5 &&
                memcmp("names", index->string_pool.pool + str_offset, 5) == 0) {
              index->names_ref_idx = ref_idx;
            }
            // ref_row_add takes care of setting ref_index in the row if it
            // succeeds
            new_row.length = real_len;
            new_row.n_kids = 0; // no kids for SYMSXP
            new_row.ref_row_idx = ref_idx;
            new_row.payload_end_voffset = stream->position(stream);
            index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = new_row.payload_end_voffset;
            break;
        }
        case ENVSXP: {
            // locked int32
            // enclosing env RDS item
            // frame RDS item
            // hashtable RDS item
            // attrib RDS item (ALWAYS there even if HAS_ATTR is false)
            new_ref.ref_kind = ENVSXP;
            ref_idx = ref_row_add(index, &new_ref);
            if (ref_idx == RDSI_NO_IDX) {
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Index Failure - Failed to add row %llu to ref table",
                         (unsigned long long) index->ref_table.n_refs);
                return rdsi_ok_or_fail(new_row.payload_start_voffset, index, RDSI_MEM_ERR, errmsgbuff);
            }
            new_row.ref_row_idx = ref_idx;
            int32_t locked;
            RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &locked), "Read failure - ENVSXP locked");
            failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true); // enclosing env
            if (failure) return failure;
            failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true); // frame
            if (failure) return failure;
            failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true); // hashtable
            if (failure) return failure;
            new_row.payload_end_voffset = stream->position(stream);
            new_row.attrib_start_voffset = stream->position(stream);
            failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true); // attrib
            if (failure) return failure;
            new_row.attrib_end_voffset = stream->position(stream);
            index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = new_row.attrib_end_voffset;
            break;
        }
        // these 3 are the same 
        case PACKAGESXP:
        case NAMESPACESXP:
        case PERSISTSXP: {
            // int32_t MUST BE 0 or error
            // n_strings int32_t
            // n_strings CHARSXP objects
            // no ATTRIBS ever
            // no children ever
            new_ref.ref_kind = (uint8_t) type;
            int32_t reserved; // error if not 0
            RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &reserved), "Read failure - InStringVec reserved");
            if (reserved != 0) {
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Bad Format - InStringVec reserved expected 0 got %d", reserved);
                return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, errmsgbuff);
            }
            int32_t n_strings;
            RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &n_strings), "Read failure - InStringVec n_strings");
            if (n_strings < 0 || (type != PERSISTSXP && n_strings < 1)) {
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Bad Format - Invalid InStringVec length %d", n_strings);
                return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, errmsgbuff);
            }
            int32_t loop_start = 0;
            if (type != PERSISTSXP) { // package or namespace, capture first string
                uint32_t inner_flags;
                RDSI_OK_OR_RET(tmppos, stream, index, read_u32(stream, &inner_flags), "Read failure - InStringVec CHARSXP flags");
                if (RDS_SXPTYPE(inner_flags) != CHARSXP) {
                    snprintf(errmsgbuff, sizeof(errmsgbuff), "Bad Format - Expected CHARSXP got %d", RDS_SXPTYPE(inner_flags));
                    return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, errmsgbuff);
                }
                int32_t inner_nbytes;
                RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &inner_nbytes), "Read failure - InStringVec CHARSXP len");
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
                failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true);
                if (failure) return -1;
            }
            ref_idx = ref_row_add(index, &new_ref);
            if (ref_idx == RDSI_NO_IDX) {
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Index Failure - Failed to add row %llu to ref table",
                         (unsigned long long) index->ref_table.n_refs);
                return rdsi_ok_or_fail(new_row.payload_start_voffset, index, RDSI_MEM_ERR, errmsgbuff);
            }
            new_row.ref_row_idx = ref_idx;
            new_row.payload_end_voffset = stream->position(stream);
            index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = new_row.payload_end_voffset;
            break;
        }
        case EXTPTRSXP: {
            // register ref first b/c PROT/TAG can refer to it
            // PROT RDS item (skip)
            // TAG RDS item (skip)
            // ATTRIB ONLY IF RDS_HASATTR - item (skip)
            // no children ever. no self payload ever (c level ptr not captured)
            new_ref.ref_kind = EXTPTRSXP;
            ref_idx = ref_row_add(index, &new_ref);
            if (ref_idx == RDSI_NO_IDX) {
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Index Failure - Failed to add row %llu to ref table",
                         (unsigned long long) index->ref_table.n_refs);
                return rdsi_ok_or_fail(new_row.payload_start_voffset, index, RDSI_MEM_ERR, errmsgbuff);
            }
            failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true); // PROT
            if (failure) return failure;
            failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true); // TAG
            if (failure) return failure;
            new_row.payload_end_voffset = stream->position(stream);
            if (RDS_HASATTR(new_row.packed_flags)) {
                new_row.attrib_start_voffset = stream->position(stream);
                failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true); // ATTRIB
                if (failure) return failure;
                new_row.attrib_end_voffset = stream->position(stream);
            }
            new_row.ref_row_idx = ref_idx;
            index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = stream->position(stream);
            break;
        }
        case WEAKREFSXP: {
            new_ref.ref_kind = WEAKREFSXP;
            ref_idx = ref_row_add(index, &new_ref);
            if (ref_idx == RDSI_NO_IDX) {
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Index Failure - Failed to add row %llu to ref table",
                         (unsigned long long) index->ref_table.n_refs);
                return rdsi_ok_or_fail(new_row.payload_start_voffset, index, RDSI_MEM_ERR, errmsgbuff);
            }
            new_row.ref_row_idx = ref_idx;
            new_row.payload_end_voffset = stream->position(stream);
            index->ref_table.ref_table[ref_idx - 1].ref_end_voffset = new_row.payload_end_voffset;
            break;
        }
        case LISTSXP:
        case LANGSXP:
        case DOTSXP:
        case CLOSXP:
        case PROMSXP:{
            // beware thousands of recursions for big LISTSXPs
            bool in_first = true;
            uint32_t cur_flags = new_row.packed_flags;
            // just keep goin instead of recursing
            while(1) {
                if (RDS_HASATTR(cur_flags)) {
                    tmppos = stream->position(stream);
                    failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true);
                    if (failure) return failure;
                    if (in_first) {
                        new_row.attrib_end_voffset = stream->position(stream);
                        new_row.attrib_start_voffset = tmppos;                            in_first = false;
                    }
                } else if (in_first) { // in_first but no attribs
                    new_row.attrib_start_voffset = UINT64_MAX;
                    new_row.attrib_end_voffset = UINT64_MAX;
                }
                in_first = false;
                if (RDS_HASTAG(cur_flags)) {
                    failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true);
                    if (failure) return failure;
                }
                // CAR, FORMALS, PRVALUE
                failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true);
                if (failure) return failure;
                // CDR handling
                if (type != LISTSXP) { // just recurse in non LISTSXP case
                    failure = read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true);
                    if (failure) return failure;
                    break;
                }
                uint32_t next_flags;
                RDSI_OK_OR_RET(tmppos, stream, index, read_u32(stream, &next_flags), "Read failure - LISTSXP next_flags");
                if (RDS_SXPTYPE(next_flags) == NILVALUE_SXP) {
                    break;
                } else if (RDS_SXPTYPE(next_flags) == LISTSXP) {
                    cur_flags = next_flags;
                    // continue on loop
                } else {
                    return rdsi_ok_or_fail(tmppos, index, RDSI_UNSUPPORTED_ERR, "Unimplemented - CDR(LISTSXP) not LISTSXP");
                }
            } // end while(1) loop
            new_row.payload_end_voffset = stream->position(stream);
            break;
        }
        case CHARSXP:
        case SPECIALSXP:
        case BUILTINSXP: {
            // len int32 -1 is NA_STRING (valid CHARSXP only)
            // 0 is ""
            // payload (if len > 0) len bytes
            // no interning into string pool
            // no attributes ever
            // no tag ever
            int32_t nbytes;
            RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &nbytes), "Read Failure - CHARSXP length");
            if (nbytes <= 0 && (type == SPECIALSXP || type == BUILTINSXP)) {
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Bad Format - SEXPTYPE %d length is zero", (int)type);
                return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, errmsgbuff);
            } else if (nbytes < -1) { // CHARSXP -1 is valid
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Bad Format - SEXPTYPE %d length less than -1 %d", (int)type, (int) nbytes);
                return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, errmsgbuff);
            }
            if (nbytes > 0) {
                tmppos = stream->position(stream);
                failure = stream->skip(stream, (uint64_t) nbytes);
                if (failure) {
                    snprintf(errmsgbuff, sizeof(errmsgbuff), "Read Failure - SEXPTYPE %d payload (%llu) bytes", (int)type, (unsigned long long) nbytes);
                    return rdsi_ok_or_fail(tmppos, index, RDSI_READ_ERR, errmsgbuff);
                }
            }
            new_row.length = (int64_t) nbytes;
            new_row.payload_end_voffset = stream->position(stream);
            break;
        }
        case CPLXSXP:
        case INTSXP:
        case REALSXP:
        case LGLSXP:
        case RAWSXP:{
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
        RDSI_OK_OR_RET(tmppos, stream, index, read_r_xlen_t(stream, index, &length), "Read Failure - xlen_t length");
        new_row.length = (int64_t) length;
        if (length > 0) {
            if ((uint64_t) length > UINT64_MAX / (uint64_t) valsize)
                return rdsi_ok_or_fail(stream->position(stream), index, RDSI_FORMAT_ERR, "Bad Format - atomic vector byte length overflow");
            uint64_t skip_bytes = (uint64_t) length * (uint64_t) valsize;
            snprintf(errmsgbuff, sizeof(errmsgbuff), "Read Failure - failed to skip %llu bytes of SEXPTYPE %d payload", (unsigned long long) skip_bytes, (int)type);
            RDSI_OK_OR_RET(tmppos, stream, index, stream->skip(stream, skip_bytes), errmsgbuff);
        }
        new_row.payload_end_voffset = stream->position(stream);
        if (RDS_HASATTR(new_row.packed_flags)) {
            RDSI_OK_OR_RET(tmppos, stream, index, read_attribs(stream, index, false, NULL, !skip, row_idx, &new_row.first_attr_elt_idx, &new_row.n_attrib), "Read Failure - attributes");
            new_row.attrib_start_voffset = tmppos;
            new_row.attrib_end_voffset = stream->position(stream);
        }
        break;
    }
    case STRSXP:
    case VECSXP:
    case EXPRSXP: {
        R_xlen_t length;
        bool index_kids = (!skip && type != STRSXP);
        bool register_names; 
        // read_r_xlen_t handles the 32 or 64 bit switch
        RDSI_OK_OR_RET(tmppos, stream, index, read_r_xlen_t(stream, index, &length), "Read Failure - STRSXP x_len_t length");
        new_row.length = (int64_t) length;
        register_names = index_kids && length > 0 && length <= INTERN_NAMES_CUTOFF;

        if (length > 0) {
            uint32_t first_kid_idx = RDSI_NO_IDX;
            if (index_kids) {
                tmppos = stream->position(stream);
                if (length >= (R_xlen_t) UINT32_MAX)
                    return rdsi_ok_or_fail(tmppos, index, RDSI_UNSUPPORTED_ERR, "Indexing Failure - container length exceeds 32-bit elt index limit");
                first_kid_idx = elt_reserve_rows(index, (uint64_t) length, RDSI_NO_IDX);
                if (first_kid_idx == RDSI_NO_IDX)
                    return rdsi_ok_or_fail(tmppos, index, RDSI_MEM_ERR, "Indexing Failure - failed to reserve child elt rows");
                new_row.first_elt_idx = first_kid_idx;
                new_row.n_kids = (uint32_t) length;
            }
            new_row.first_elt_voffset = stream ->position(stream);
            for (R_xlen_t i =0; i < length; i++) {
                tmppos = stream->position(stream);
                failure = read_item(stream, index, index_kids ? first_kid_idx + (uint32_t) i : RDSI_NO_IDX, row_idx, !index_kids);
                if (failure) {
                    snprintf(errmsgbuff, sizeof(errmsgbuff), "Read failed - element %llu of SEXPTYPE %d", (unsigned long long) i, (int)type);
                    return rdsi_ok_or_fail(tmppos, index, failure, errmsgbuff);
                }
            }
        }
        new_row.payload_end_voffset = stream->position(stream);
        if (RDS_HASATTR(new_row.packed_flags)) {
            uint32_t name_idx_out = RDSI_NO_IDX;
            RDSI_OK_OR_RET(tmppos, stream, index, read_attribs(stream, index, register_names, &name_idx_out, !skip, row_idx, &new_row.first_attr_elt_idx, &new_row.n_attrib), "Read Failure - attributes");
            new_row.attrib_start_voffset = tmppos;
            if (register_names && name_idx_out != RDSI_NO_IDX) {
                new_row.first_names_idx = name_idx_out;
            }
            new_row.attrib_end_voffset = stream->position(stream);
        }
        break;
    }
    // serialization format specific SXPTYPEs
    case NILVALUE_SXP:
    case GLOBALENV_SXP:
    case UNBOUNDVALUE_SXP:
    case MISSINGARG_SXP:
    case BASENAMESPACE_SXP:
    case EMPTYENV_SXP:
    case BASEENV_SXP:
        // empty payload, no attributes no tag    
        new_row.payload_end_voffset = stream->position(stream);
        new_row.length = 0;
        break;
    case S4SXP:
        new_row.payload_end_voffset = stream->position(stream);
        if (RDS_HASATTR(packed_flags)) {
            RDSI_OK_OR_RET(tmppos, stream, index, read_attribs(stream, index, false, NULL, !skip, row_idx, &new_row.first_attr_elt_idx, &new_row.n_attrib), "Read Failure - Attributes");
            new_row.attrib_start_voffset = tmppos;
            new_row.attrib_end_voffset = stream->position(stream);
        }
        break;
    case ALTREP_SXP:
        // info RDS item
        // state RDS item
        // attribs always present
        RDSI_OK_OR_RET(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Altrep info");
        RDSI_OK_OR_RET(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Altrep state");
        new_row.payload_end_voffset = stream->position(stream);
        RDSI_OK_OR_RET(tmppos, stream, index, read_attribs(stream, index, false, NULL, !skip, row_idx, &new_row.first_attr_elt_idx, &new_row.n_attrib), "Read Failure - Attributes");
        new_row.attrib_start_voffset = tmppos;
        new_row.attrib_end_voffset = stream->position(stream);
        break;
    case BCODESXP:{
        int32_t nconst;
        RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &nconst), "Read failure - BCODESXP nconst");
        if (nconst < 0 ) return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Read Failure - BCODESXP nconst is negative");
        RDSI_OK_OR_RET(tmppos, stream, index, read_bc1(stream, index), "Read Failure - Bytecode constant");
        new_row.payload_end_voffset = stream->position(stream);
        break;
    }

    default:
      snprintf(errmsgbuff, sizeof(errmsgbuff), "Unsupported SEXPTYPE %d", type);
      return rdsi_ok_or_fail(new_row.payload_start_voffset, index,
                             RDSI_UNSUPPORTED_ERR, errmsgbuff);
    }
    if (!skip) {
      if (!row_out) {
        failure = elt_row_add(index, &new_row, row_idx);
        if (failure) {
          snprintf(errmsgbuff, sizeof(errmsgbuff),
                   "Index Failure - Failed to add row %llu to elt table",
                   (unsigned long long)(row_idx != RDSI_NO_IDX
                                            ? (uint64_t) row_idx
                                            : (uint64_t) index->elt_table.n_elts));
          return rdsi_ok_or_fail(new_row.payload_start_voffset, index,
                                 RDSI_MEM_ERR, errmsgbuff);
        }
      } else {
        *row_out = new_row;
      }
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t ref_event_add(rdsi_index_t *index, offset voffset,
                                   uint32_t ref_idx, uint8_t nbytes, uint8_t is_def) {
    rdsi_return_t failure;
    RDSI_MAYBE_GROW(index->ref_event_table.events,
                    index->ref_event_table.n_events,
                    index->ref_event_table.max_n_events, 1, 65536, failure);
    if (failure) return failure;
    rdsi_ref_event_t ev = {
        .voffset = voffset,
        .ref_idx = ref_idx,
        .nbytes  = nbytes,
        .is_def  = is_def
    };
    index->ref_event_table.events[index->ref_event_table.n_events] = ev;
    index->ref_event_table.n_events++;
    return RDSI_SUCCESS;
}

// return newly added 1-based index or RDSI_NO_IDX for failure
static uint32_t ref_row_add(rdsi_index_t *index, rdsi_ref_row_t *new_row){
    rdsi_return_t failure;
    RDSI_MAYBE_GROW(index->ref_table.ref_table, index->ref_table.n_refs, index->ref_table.max_n_refs, 1, 16384, failure);
    if (failure) return RDSI_NO_IDX;
    uint32_t next_idx = index->ref_table.n_refs;
    failure = ref_event_add(index, new_row->ref_voffset, next_idx + 1, 0, 1);
    if (failure) return RDSI_NO_IDX;
    // 1 indexed
    new_row->ref_index = next_idx + 1;
    index->ref_table.ref_table[next_idx] = *new_row;
    // n is last index + 1 b/c 0-indexed
    index->ref_table.n_refs = next_idx + 1;
    return next_idx + 1;
}

// *always* add nrows to array, returns start index or RDSI_NO_IDX on failure
static uint32_t elt_reserve_rows(rdsi_index_t *index, uint64_t nrows, uint32_t curstart) {
    uint64_t start = (curstart == RDSI_NO_IDX) ? (uint64_t) index->elt_table.n_elts : (uint64_t) curstart;
    rdsi_return_t failure;
    RDSI_MAYBE_GROW(index->elt_table.elt_table, start, index->elt_table.max_n_elts, nrows, 2000000, failure);
    if (failure) return RDSI_NO_IDX;
    if (start + nrows > index->elt_table.n_elts)
        index->elt_table.n_elts = (uint32_t) (start + nrows);
    return (uint32_t) start;
}

static rdsi_return_t elt_row_add(rdsi_index_t *index, rdsi_elt_row_t *newrow, uint32_t idx) {
    if (idx == RDSI_NO_IDX) {
        if (index->elt_table.n_elts >= UINT32_MAX - 1)
            return rdsi_ok_or_fail(newrow->payload_start_voffset, index, RDSI_MEM_ERR, "Index Failure - elt table exceeds 32-bit index limit");
        idx = index->elt_table.n_elts;
    }
    uint32_t idx_out = elt_reserve_rows(index, 1, idx);
    if(idx_out != idx) {
        char errmsgbuff[ERR_BUFF_SIZE];
        snprintf(errmsgbuff, sizeof(errmsgbuff), "Index Failure - Failed to add row %u to elt table", idx);
        return rdsi_ok_or_fail(newrow->payload_start_voffset, index, RDSI_MEM_ERR, errmsgbuff);
    }
    index->elt_table.elt_table[idx_out] = *newrow;
    if (idx_out + 1 > index->elt_table.n_elts)
        index->elt_table.n_elts = idx_out + 1;
    return RDSI_SUCCESS;
}


static uint32_t name_reserve_rows(rdsi_index_t *index, uint32_t curstart, uint32_t newrows) {
    uint64_t start = (curstart == RDSI_NO_IDX) ? (uint64_t) index->name_table.n_names : (uint64_t) curstart;
    rdsi_return_t failure;
    RDSI_MAYBE_GROW(index->name_table.name_table, start, index->name_table.max_n_names, newrows, 4096, failure);
    if (failure) return RDSI_NO_IDX;
    return (uint32_t) start;
}


// receives stream positioned at a STRSXP
static uint32_t read_names_into_table(rdsi_input_t *stream, rdsi_index_t *index, uint32_t packed_flags) {
    uint32_t char_flags;
    int32_t cur_nbytes;
    R_xlen_t length;
    rdsi_return_t failure;
    offset str_pool_offset;
    uint32_t name_idx;
    offset tmppos = stream->position(stream);
    rdsi_name_row_t cur_name = {0};
    char errmsgbuff[ERR_BUFF_SIZE];
    // length (num of CHARSXPs)
    tmppos = stream->position(stream);
    failure = rdsi_ok_or_fail(tmppos, index, read_r_xlen_t(stream, index, &length), "Read Failure - Names length");
    if(failure) return RDSI_NO_IDX;
    tmppos = stream->position(stream);
    name_idx = name_reserve_rows(index, RDSI_NO_IDX, (uint32_t) length);
    if (name_idx == RDSI_NO_IDX) {
        snprintf(errmsgbuff, sizeof(errmsgbuff), "Indexing Failure - failed to reserve names table elements.");
        rdsi_ok_or_fail(tmppos, index, RDSI_MEM_ERR, errmsgbuff);
        return RDSI_NO_IDX;
    }
    for (int32_t i = 0; i < length; i++) {
        tmppos = stream->position(stream);
        failure = rdsi_ok_or_fail(tmppos, index, read_u32(stream, &char_flags), "Read Failure - Names element packed flags");
        if(failure) return RDSI_NO_IDX;
        if (RDS_SXPTYPE(char_flags) != CHARSXP) {
            rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Value - names element not a CHARSXP");
            return RDSI_NO_IDX;
        }
        tmppos = stream->position(stream);
        failure = rdsi_ok_or_fail(tmppos, index, read_i32(stream, &cur_nbytes), "Read Failure - Names element nbytes");
        if(failure) return RDSI_NO_IDX;
        if (cur_nbytes > 0) {
          tmppos = stream->position(stream);
          str_pool_offset = read_into_string_pool(stream, index, cur_nbytes);
          if (str_pool_offset == UINT64_MAX) {
            snprintf(errmsgbuff, sizeof(errmsgbuff),
                     "Indexing Failure - failed to add string entry %d to "
                     "names table.",
                     i);
            rdsi_ok_or_fail(tmppos, index, RDSI_MEM_ERR, errmsgbuff);
            return RDSI_NO_IDX;
          }
          cur_name.str_offset = str_pool_offset;
          // pool_nbytes is updated by read_string_entry so this should be fine
          cur_name.str_nbytes = index->string_pool.pool_nbytes - str_pool_offset;
        } else if (cur_nbytes < -1) {
          rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR,
                          "Bad Value - names element length < -1");
          return RDSI_NO_IDX;
        }  else {
          cur_name.str_offset = UINT64_MAX;
          cur_name.str_nbytes = 0;
        }

        index->name_table.name_table[name_idx + i] = cur_name;
    }
    if (RDS_HASATTR(packed_flags)) {
        tmppos = stream->position(stream);
        failure = rdsi_ok_or_fail(tmppos, index, read_attribs(stream, index, false, NULL, false, RDSI_NO_IDX, NULL, NULL), "Read Failure - Attributes on names");
        if (failure) return RDSI_NO_IDX;
    }
    index->name_table.n_names += (uint32_t) length;
    return name_idx;
}

rdsi_return_t rdsi_ok_or_fail(offset fail_voffset, rdsi_index_t *index, rdsi_return_t code, const char *msg) {
    if (code == RDSI_SUCCESS || index->first_error.err_code != RDSI_SUCCESS) {
        return code;
    }
    rdsi_error_t new_err;
    new_err.err_code = code;
    snprintf(new_err.msg, sizeof(new_err.msg), "%s", msg);
    new_err.fail_voffset = fail_voffset;
    index->first_error = new_err;
    return code;
}

// never adds elements to the elt table
// optionally reads names attribute into names table
static rdsi_return_t read_attribs(rdsi_input_t *stream, rdsi_index_t *index,
     bool capture_names, uint32_t *name_idx_out,
      bool index_attrs, uint32_t parent_idx,
      uint32_t *first_attr_idx_out, uint32_t *n_attrs_out) {
    offset tmppos;
    uint32_t names_idx;
    uint32_t cur_flags, tag_flags, car_flags;
    bool is_names;
    uint32_t cur_ref_idx;
    rdsi_return_t failure;
    uint32_t cur_tag_ref_idx = RDSI_NO_IDX;
    char errmsgbuff[ERR_BUFF_SIZE];
    uint32_t nattribs = 0;
    uint32_t max_nattribs = 16;
    rdsi_elt_row_t *scratch_rows = NULL;
    if (index_attrs) {
      scratch_rows =
          calloc(max_nattribs, sizeof(rdsi_elt_row_t));
      if (!scratch_rows) {
        snprintf(errmsgbuff, sizeof(errmsgbuff),
                 "Indexing Failure - failed to reserve scratch space for up to "
                 "%d attributes",
                 max_nattribs);
        return rdsi_ok_or_fail(UINT64_MAX, index, RDSI_MEM_ERR, errmsgbuff);
      }
    }
    while (1) {
        RDSI_OK_OR_RET_FREE(tmppos, stream, index, read_u32(stream, &cur_flags), "Read Failure - Single attribute packed_flags", scratch_rows);
        if (RDS_SXPTYPE(cur_flags) == NILVALUE_SXP) break;
        if (RDS_HASATTR(cur_flags)) {
            // always skip and never capture names on attributes of attributes
            RDSI_OK_OR_RET_FREE(tmppos, stream, index, read_attribs(stream, index, false, NULL, false, RDSI_NO_IDX, NULL, NULL), "Read Failure - Attributes on attribute payload", scratch_rows);
        }
        cur_tag_ref_idx = RDSI_NO_IDX;
        is_names = false;
        if (RDS_HASTAG(cur_flags)) {
            RDSI_OK_OR_RET_FREE(tmppos, stream, index, read_u32(stream, &tag_flags), "Read Failure - Tag on attribute", scratch_rows);

            if (RDS_SXPTYPE(tag_flags) == REFSXP) {
                offset tag_start_voffset = tmppos;
                uint8_t tag_nbytes = 4;
                cur_ref_idx = RDS_REF_IDX(tag_flags);
                if (cur_ref_idx == 0) {
                    RDSI_ON_ERR_FREE_RET(scratch_rows,
                                      rdsi_ok_or_fail(tmppos, index, read_u32(stream, &cur_ref_idx), "Read Failure - Extended REFSXP tag"));
                    if (cur_ref_idx == 0) {
                        free(scratch_rows);
                        return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - ref idx 0 on attribute tag");
                    }
                    tag_nbytes = 8;
                }
                if (cur_ref_idx > index->ref_table.n_refs) {
                    free(scratch_rows);
                    return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - attribute tag REFSXP index out of range");
                }
                if (index->ref_table.ref_table[cur_ref_idx - 1].ref_kind != SYMSXP) {
                    free(scratch_rows);
                    return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Format - attribute tag REFSXP does not refer to SYMSXP");
                }
                if (stream->position(stream) != tag_start_voffset + tag_nbytes) {
                    free(scratch_rows);
                    return rdsi_ok_or_fail(tag_start_voffset, index, RDSI_READ_ERR, "Read Failure - unexpected stream position after attribute tag REFSXP");
                }
                RDSI_ON_ERR_FREE_RET(scratch_rows,
                                  rdsi_ok_or_fail(tag_start_voffset, index,
                                                  ref_event_add(index, tag_start_voffset, cur_ref_idx, tag_nbytes, 0),
                                                  "Index Failure - Failed to add attribute tag REFSXP event"));
                cur_tag_ref_idx = cur_ref_idx;
                is_names = cur_ref_idx == index->names_ref_idx;
            } else if (RDS_SXPTYPE(tag_flags) == SYMSXP) {
                RDSI_ON_ERR_FREE_RET(scratch_rows,
                                  rdsi_ok_or_fail(tmppos, index, read_item_content(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true, tmppos, tag_flags, NULL), "Read Failure - TAG symbol"));
                cur_tag_ref_idx = (uint32_t) (index->ref_table.n_refs);
                is_names = index->names_ref_idx == cur_tag_ref_idx;
            } else {
                free(scratch_rows);
                return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Invalid tag on attribute");
            }
        }
        RDSI_OK_OR_RET_FREE(tmppos, stream, index, read_u32(stream, &car_flags), "Read Failure - Attribute CAR flags", scratch_rows);
        if (capture_names && is_names && RDS_SXPTYPE(car_flags) == STRSXP) {
            names_idx = read_names_into_table(stream, index, car_flags);
            if (names_idx == RDSI_NO_IDX) {
                snprintf(errmsgbuff, sizeof(errmsgbuff), "Indexing Failure - failed to add names to names table.");
                return rdsi_ok_or_fail(tmppos, index, RDSI_MEM_ERR, errmsgbuff);
            }
            if (name_idx_out) *name_idx_out = names_idx;
            cur_tag_ref_idx = index->names_ref_idx;
            if (index_attrs) {
                scratch_rows[nattribs]                       = RDSI_EMPTY_ELT_ROW;
                scratch_rows[nattribs].packed_flags          = car_flags;
                scratch_rows[nattribs].attr_tag_ref_idx      = index->names_ref_idx;
                scratch_rows[nattribs].length                = index->name_table.n_names - names_idx;
                scratch_rows[nattribs].payload_start_voffset = tmppos;
                scratch_rows[nattribs].payload_end_voffset   = stream->position(stream);
                scratch_rows[nattribs].parent_idx            = parent_idx;
            }
        } else {
            RDSI_ON_ERR_FREE_RET(scratch_rows,
                              rdsi_ok_or_fail(tmppos, index, read_item_content(stream, index, RDSI_NO_IDX, parent_idx, !index_attrs, tmppos, car_flags, index_attrs ? scratch_rows + nattribs : NULL), "Read Failure - Attribute value"));
            if (index_attrs) scratch_rows[nattribs].attr_tag_ref_idx = cur_tag_ref_idx;
        }
        nattribs++;
        if (index_attrs) {
            RDSI_MAYBE_GROW(scratch_rows, nattribs, max_nattribs, 1, 256, failure);
            if (failure) {
                free(scratch_rows);
                snprintf(errmsgbuff, sizeof(errmsgbuff),
                       "Indexing Failure - failed to reserve scratch space for %u attributes",
                       nattribs + 1);
                return rdsi_ok_or_fail(UINT64_MAX, index, failure, errmsgbuff);
            }
        }
    }
    tmppos = stream->position(stream);
    uint32_t attr_elt_idx = RDSI_NO_IDX;
    if (index_attrs && nattribs > 0) {
      attr_elt_idx = elt_reserve_rows(index, nattribs, RDSI_NO_IDX);
      if (attr_elt_idx == RDSI_NO_IDX) {
        snprintf(errmsgbuff, sizeof(errmsgbuff),
                 "Indexing Failure - failed to reserve element rows for %d "
                 "attributes",
                 nattribs);
        return rdsi_ok_or_fail(tmppos, index, RDSI_MEM_ERR, errmsgbuff);
      }
      for (uint32_t i = 0; i < nattribs; i++) {
        RDSI_OK_OR_RET_FREE(tmppos, stream, index,
            elt_row_add(index, scratch_rows + i, attr_elt_idx + i),
            "Failed to add elt row for attribute value.", scratch_rows);
        if (scratch_rows[i].n_kids > 0 &&
            scratch_rows[i].first_elt_idx != RDSI_NO_IDX) {
          for (uint32_t k = 0; k < scratch_rows[i].n_kids; k++) {
            index->elt_table.elt_table[scratch_rows[i].first_elt_idx + k]
                .parent_idx = attr_elt_idx + i;
          }
        }
        if (scratch_rows[i].n_attrib > 0 &&
            scratch_rows[i].first_attr_elt_idx != RDSI_NO_IDX) {
          for (uint32_t k = 0; k < scratch_rows[i].n_attrib; k++) {
            index->elt_table.elt_table[scratch_rows[i].first_attr_elt_idx + k]
                .parent_idx = attr_elt_idx + i;
          }
        }
      }
      if (n_attrs_out) *n_attrs_out = nattribs;
      if (first_attr_idx_out) *first_attr_idx_out = attr_elt_idx;
    }
    free(scratch_rows);
    return RDSI_SUCCESS;
}

static rdsi_return_t read_bc1( rdsi_input_t *stream, rdsi_index_t *index) {
    rdsi_return_t failure;
    int32_t nconst, ctype;
    offset tmppos;
    // code
    RDSI_OK_OR_RET(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Bytecode Code");
    // constant pool
    RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &nconst), "Read Failure - Bytecode constant pool length");
    if (nconst < 0) return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Read Failure - Bytecode constant pool length is negative");
    for (int32_t i = 0; i < nconst; i++) {
        RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &ctype), "Read Failure - constant pool type");
        tmppos = stream->position(stream);
        switch (ctype) {
            case BCODESXP:
                failure = rdsi_ok_or_fail(tmppos, index, read_bc1(stream, index), "Read Failure - constant pool BCODESXP");
                break;
            case LANGSXP:
            case LISTSXP:
            case BCREPDEF:
            case BCREPREF:
            case ATTRLANGSXP:
            case ATTRLISTSXP:
                failure = rdsi_ok_or_fail(tmppos, index, read_bclang(stream, index, ctype), "Read Failure - constant pool LANGSXP");
                break;
            default:
                failure = rdsi_ok_or_fail(tmppos, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - constant pool value");
                break;
        }
        if (failure) return failure;
    }
    

    return RDSI_SUCCESS;
}

static rdsi_return_t read_bclang( rdsi_input_t *stream, rdsi_index_t *index, int32_t type) {
    offset tmppos;
    int32_t val32, real_type;
    // all cases are pure consumption + symbol reference registration
    // we don't care about the values at all for index building
    switch (type) {
        case BCREPREF:
            // don't need to track values, just consume 4 bytes from stream      
            RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &val32), "Read Failure - Bytecode BCREPREF pos");
            break;
        case BCREPDEF:
        case ATTRLANGSXP:
        case ATTRLISTSXP:
        case LANGSXP:
        case LISTSXP:
            real_type = type;
            if (type == BCREPDEF) {
                RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &val32), "Read Failure - Bytecode BCRPDEF pos");
                RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &real_type), "Read Failure - Bytecode BCRPDEF type");
            }
            if (real_type == ATTRLANGSXP || real_type == ATTRLISTSXP) {
                // consume attributes
                RDSI_OK_OR_RET(tmppos, stream, index, read_attribs(stream, index, false, NULL, false, RDSI_NO_IDX, NULL, NULL), "Read Failure - Bytecode attributes");
            }
            // consume tag (always), NILVALUE_SXP for no tag
            RDSI_OK_OR_RET(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Bytecode tag");
            // CAR
            RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &val32), "Read Failure - Bytecode CAR type");
            // recurse into CAR
            RDSI_OK_OR_RET(tmppos, stream, index, read_bclang(stream, index, val32), "Read Failure - Bytecode CAR");
            // CDR
            RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &val32), "Read Failure - Bytecode CDR type");
            // recurse into CDR
            RDSI_OK_OR_RET(tmppos, stream, index, read_bclang(stream, index, val32), "Read Failure - Bytecode CDR");
            break;
        default:
            // normal RDS item
            RDSI_OK_OR_RET(tmppos, stream, index, read_item(stream, index, RDSI_NO_IDX, RDSI_NO_IDX, true), "Read Failure - Bytecode leaf value");
            break;
    }
    return RDSI_SUCCESS;
}

static offset read_raw(void *rdsi_in, void *buf, uint64_t n) {
    offset ret;
    FILE *fp = (FILE *)((rdsi_input_t *)rdsi_in)->stream;
    int64_t read_out = fread(buf, 1, (size_t)n, fp);
    ret = (offset) read_out != n ? UINT64_MAX : n;
    return ret;
}

static int skip_raw(void *rdsi_in, uint64_t n) {
    FILE *fp = (FILE *)((rdsi_input_t *)rdsi_in)->stream;
    int64_t seek_out = RDSI_FSEEK(fp, (int64_t)n, SEEK_CUR);
    return (seek_out == 0) ? 0 : -1;
}

static int seek_raw(void *rdsi_in, offset pos) {
    FILE *fp = (FILE *)((rdsi_input_t *)rdsi_in)->stream;
    int64_t seek_out = RDSI_FSEEK(fp, (int64_t)pos, SEEK_SET);
    return (seek_out == 0) ? 0 : -1;
}

static offset position_raw(void *rdsi_in) {
    offset ret;
    FILE *fp = (FILE *)((rdsi_input_t *)rdsi_in)->stream;
    int64_t tell_out =  RDSI_FTELL(fp);
    if (tell_out < 0) ret = UINT64_MAX;
    else ret = (offset) tell_out;
    return ret;
}

rdsi_return_t read_r_xlen_t(rdsi_input_t *stream, rdsi_index_t *index, R_xlen_t *buf) {
    uint32_t lo, hi;
    int32_t len;
    R_xlen_t out;
    offset tmppos;
    RDSI_OK_OR_RET(tmppos, stream, index, read_i32(stream, &len), "Read Failure - initial 32 bits of r_xlen_t");
    if (len < -1) return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Bad Value - R_xlen_t initial 32-bit < -1");
    if (len >= 0) {
        *buf = (R_xlen_t)len;
        return RDSI_SUCCESS;
    }
    lo = 0;
    RDSI_OK_OR_RET(tmppos, stream, index, read_u32(stream, &hi), "Read Failure - R_xlen_t hi failed");
    RDSI_OK_OR_RET(tmppos, stream, index, read_u32(stream, &lo), "Read Failure - R_xlen_t lo failed");

    out = (R_xlen_t)(((uint64_t)hi) << 32 | (uint64_t)lo);
    if (out < 0) return rdsi_ok_or_fail(tmppos, index, RDSI_FORMAT_ERR, "Read Failure - R_xlen_t negative 64bit value.");
    *buf = out;
    return RDSI_SUCCESS;
}
