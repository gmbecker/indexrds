#include "indexrds.h"

#define RDSI_WRITE_FIELD(strct, field, fp) do {\
    if (fwrite(&((strct)->field), sizeof((strct)->field), 1, (fp)) != 1) return RDSI_WRITE_ERR; \
} while(0)
#define RDSI_WRITE_ARRAY_FIELD(strct, arrfield, nbfield, fp) do {\
    RDSI_WRITE_FIELD((strct), nbfield, (fp)); \
    if ((strct)->nbfield > 0 && ((size_t)( (strct)->nbfield) > fwrite((strct)->arrfield, sizeof(*((strct)->arrfield)), (strct)->nbfield, (fp)))) return RDSI_WRITE_ERR; \
} while(0)

#define RDSI_READ_FIELD(strct, field, fp) do {\
    if (fread(&((strct)->field), sizeof((strct)->field), 1, (fp)) != 1) \
        return RDSI_READ_ERR; \
} while (0)

#define RDSI_READ_ARRAY_FIELD(strct, arrfield, nbfield, fp) do {\
    RDSI_READ_FIELD((strct), nbfield, (fp)); \
    if ((int64_t)(strct)->nbfield < 0) return RDSI_FORMAT_ERR; \
    if ((strct)->nbfield > 0) {\
        if ((uint64_t)(strct)->nbfield > SIZE_MAX / sizeof(*((strct)->arrfield))) \
            return RDSI_MEM_ERR; \
        (strct)->arrfield = calloc((size_t)(strct)->nbfield, sizeof(*((strct)->arrfield))); \
        if (!(strct)->arrfield) \
            return RDSI_MEM_ERR; \
        if (fread((strct)->arrfield, sizeof(*((strct)->arrfield)), (size_t)(strct)->nbfield, (fp)) != (size_t)(strct)->nbfield) \
            return RDSI_READ_ERR; \
    }\
} while (0)

static rdsi_return_t write_header_block(const rdsi_header_t *header, FILE *fp) {
    if (!header || !fp) return RDSI_FORMAT_ERR;

    static const uint8_t rdsi_magic[4] = {'R', 'D', 'S', 'I'};
    if (fwrite(rdsi_magic, 1, sizeof(rdsi_magic), fp) != sizeof(rdsi_magic))
        return RDSI_WRITE_ERR;

    // endianness of the serialized .rdsi index data itself (not the target .rds file)
    uint16_t endian_probe = 1;
    uint8_t index_is_little_endian = *(const uint8_t *)&endian_probe;
    if (fwrite(&index_is_little_endian, sizeof(index_is_little_endian), 1, fp) != 1)
        return RDSI_WRITE_ERR;

    RDSI_WRITE_FIELD(header, index_version, fp);

    // serialize enums as fixed-width integers
    uint32_t seek_mode_u32 = (uint32_t)header->seek_mode;
    uint8_t serial_mode_u8 = (uint8_t)header->serial_mode;
    uint32_t serial_type_u32 = (uint32_t)header->serial_type;
    if (fwrite(&seek_mode_u32, sizeof(seek_mode_u32), 1, fp) != 1) return RDSI_WRITE_ERR;
    if (fwrite(&serial_mode_u8, sizeof(serial_mode_u8), 1, fp) != 1) return RDSI_WRITE_ERR;
    if (fwrite(&serial_type_u32, sizeof(serial_type_u32), 1, fp) != 1) return RDSI_WRITE_ERR;

    RDSI_WRITE_FIELD(header, magic, fp);
    RDSI_WRITE_FIELD(header, target_size, fp);
    RDSI_WRITE_FIELD(header, target_mtime, fp);
    RDSI_WRITE_FIELD(header, target_crc, fp);
    RDSI_WRITE_FIELD(header, serial_format_vers, fp);
    RDSI_WRITE_FIELD(header, format_write_vers, fp);
    RDSI_WRITE_FIELD(header, min_read_vers, fp);
    RDSI_WRITE_FIELD(header, data_start_voffset, fp);

    RDSI_WRITE_ARRAY_FIELD(header, encod_str, encod_str_bytes, fp);
    RDSI_WRITE_ARRAY_FIELD(header, raw_header, raw_header_nbytes, fp);
    return RDSI_SUCCESS;
}

static rdsi_return_t write_seek_table(const rdsi_seek_table_t *st, FILE *fp) {
    if (!st || !fp) return RDSI_FORMAT_ERR;
    uint32_t seek_mode_u32 = (uint32_t)st->seek_mode;
    if (fwrite(&seek_mode_u32, sizeof(seek_mode_u32), 1, fp) != 1) return RDSI_WRITE_ERR;
    RDSI_WRITE_FIELD(st, seek_row_bytes, fp);
    RDSI_WRITE_FIELD(st, n_seek_rows, fp);
    if (st->n_seek_rows > 0 && st->seek_row_bytes > 0) {
        if (!st->seek_data ||
            fwrite(st->seek_data, (size_t)st->seek_row_bytes, (size_t)st->n_seek_rows, fp) != (size_t)st->n_seek_rows)
            return RDSI_WRITE_ERR;
    }
    return RDSI_SUCCESS;
}

rdsi_return_t write_rdsi_file(rdsi_index_t *index, FILE *fp) {
    if (!index || !fp) return RDSI_FORMAT_ERR;
    if (index->first_error.err_code != RDSI_SUCCESS) return index->first_error.err_code;

    RDSI_RET_ON_ERR(write_header_block(&index->header, fp));
    RDSI_WRITE_FIELD(index, names_ref_idx, fp);
    RDSI_WRITE_FIELD(index, class_ref_idx, fp);
    RDSI_WRITE_ARRAY_FIELD(&index->ref_table, ref_table, extent.n_used, fp);
    RDSI_WRITE_ARRAY_FIELD(&index->ref_event_table, events, extent.n_used, fp);
    RDSI_WRITE_ARRAY_FIELD(&index->elt_table, elt_table, extent.n_used, fp);
    RDSI_WRITE_ARRAY_FIELD(&index->name_table, name_table, extent.n_used, fp);
    RDSI_WRITE_ARRAY_FIELD(&index->class_table, name_table, extent.n_used, fp);
    RDSI_WRITE_ARRAY_FIELD(&index->string_pool, pool, pool_nbytes, fp);
    RDSI_RET_ON_ERR(write_seek_table(&index->seek_table, fp));
    RDSI_RET_ON_ERR(write_seek_table(&index->strsxp_lookup.strsxp_registry, fp));
    RDSI_RET_ON_ERR(write_seek_table(&index->strsxp_lookup.charsxp_chkpts, fp));
    return RDSI_SUCCESS;
}

static rdsi_return_t read_header_block(rdsi_header_t *header, FILE *fp) {
    if (!header || !fp) return RDSI_FORMAT_ERR;

    uint8_t rdsi_magic[4];
    if (fread(rdsi_magic, 1, sizeof(rdsi_magic), fp) != sizeof(rdsi_magic))
        return RDSI_READ_ERR;
    if (memcmp(rdsi_magic, "RDSI", 4) != 0)
        return RDSI_FORMAT_ERR;

    uint8_t index_is_little_endian = 0;
    if (fread(&index_is_little_endian, sizeof(index_is_little_endian), 1, fp) != 1)
        return RDSI_READ_ERR;
    uint16_t endian_probe = 1;
    uint8_t host_is_little_endian = *(const uint8_t *)&endian_probe;
    if (index_is_little_endian != host_is_little_endian)
        return RDSI_UNSUPPORTED_ERR;

    RDSI_READ_FIELD(header, index_version, fp);

    uint32_t seek_mode_u32 = 0;
    uint8_t serial_mode_u8 = 0;
    uint32_t serial_type_u32 = 0;
    if (fread(&seek_mode_u32, sizeof(seek_mode_u32), 1, fp) != 1) return RDSI_READ_ERR;
    if (fread(&serial_mode_u8, sizeof(serial_mode_u8), 1, fp) != 1) return RDSI_READ_ERR;
    if (fread(&serial_type_u32, sizeof(serial_type_u32), 1, fp) != 1) return RDSI_READ_ERR;
    header->seek_mode = (seek_mode_t)seek_mode_u32;
    header->serial_mode = (serial_mode_t)serial_mode_u8;
    header->serial_type = (rdsi_file_type_t)serial_type_u32;

    RDSI_READ_FIELD(header, magic, fp);
    RDSI_READ_FIELD(header, target_size, fp);
    RDSI_READ_FIELD(header, target_mtime, fp);
    RDSI_READ_FIELD(header, target_crc, fp);
    RDSI_READ_FIELD(header, serial_format_vers, fp);
    RDSI_READ_FIELD(header, format_write_vers, fp);
    RDSI_READ_FIELD(header, min_read_vers, fp);
    RDSI_READ_FIELD(header, data_start_voffset, fp);

    RDSI_READ_ARRAY_FIELD(header, encod_str, encod_str_bytes, fp);
    RDSI_READ_ARRAY_FIELD(header, raw_header, raw_header_nbytes, fp);
    return RDSI_SUCCESS;
}

static rdsi_return_t read_seek_table(rdsi_seek_table_t *st, FILE *fp) {
    if (!st || !fp) return RDSI_FORMAT_ERR;
    uint32_t seek_mode_u32 = 0;
    if (fread(&seek_mode_u32, sizeof(seek_mode_u32), 1, fp) != 1) return RDSI_READ_ERR;
    st->seek_mode = (seek_mode_t)seek_mode_u32;
    RDSI_READ_FIELD(st, seek_row_bytes, fp);
    RDSI_READ_FIELD(st, n_seek_rows, fp);
    if (st->n_seek_rows > 0 && st->seek_row_bytes > 0) {
        if ((uint64_t)st->n_seek_rows > SIZE_MAX / (uint64_t)st->seek_row_bytes)
            return RDSI_MEM_ERR;
        st->seek_data = calloc((size_t)st->n_seek_rows, (size_t)st->seek_row_bytes);
        if (!st->seek_data) return RDSI_MEM_ERR;
        if (fread(st->seek_data, (size_t)st->seek_row_bytes, (size_t)st->n_seek_rows, fp) != (size_t)st->n_seek_rows)
            return RDSI_READ_ERR;
        st->max_n_seek_rows = st->n_seek_rows;
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t read_rdsi_body(rdsi_index_t *index, FILE *fp) {
    RDSI_RET_ON_ERR(read_header_block(&index->header, fp));
    RDSI_READ_FIELD(index, names_ref_idx, fp);
    RDSI_READ_FIELD(index, class_ref_idx, fp);

    RDSI_READ_ARRAY_FIELD(&index->ref_table, ref_table, extent.n_used, fp);
    index->ref_table.extent.n_alloc = index->ref_table.extent.n_used;

    RDSI_READ_ARRAY_FIELD(&index->ref_event_table, events, extent.n_used, fp);
    index->ref_event_table.extent.n_alloc = index->ref_event_table.extent.n_used;

    RDSI_READ_ARRAY_FIELD(&index->elt_table, elt_table, extent.n_used, fp);
    index->elt_table.extent.n_alloc = index->elt_table.extent.n_used;

    RDSI_READ_ARRAY_FIELD(&index->name_table, name_table, extent.n_used, fp);
    index->name_table.extent.n_alloc = index->name_table.extent.n_used;

    RDSI_READ_ARRAY_FIELD(&index->class_table, name_table, extent.n_used, fp);
    index->class_table.extent.n_alloc = index->class_table.extent.n_used;

    RDSI_READ_ARRAY_FIELD(&index->string_pool, pool, pool_nbytes, fp);
    index->string_pool.max_pool_nbytes = index->string_pool.pool_nbytes;

    RDSI_RET_ON_ERR(read_seek_table(&index->seek_table, fp));
    RDSI_RET_ON_ERR(read_seek_table(&index->strsxp_lookup.strsxp_registry, fp));
    RDSI_RET_ON_ERR(read_seek_table(&index->strsxp_lookup.charsxp_chkpts, fp));
    return RDSI_SUCCESS;
}

rdsi_return_t read_rdsi_file(FILE *fp, const char *target_filename, rdsi_index_t **index_out) {
    if (!fp || !index_out) return RDSI_FORMAT_ERR;
    *index_out = NULL;

    rdsi_index_t *index = calloc(1, sizeof(rdsi_index_t));
    if (!index) return RDSI_MEM_ERR;

    if (target_filename) {
        size_t flen = strlen(target_filename) + 1;
        index->filename = malloc(flen);
        if (!index->filename) {
            free_rdsi_index(index);
            return RDSI_MEM_ERR;
        }
        memcpy(index->filename, target_filename, flen);
    }

    rdsi_return_t rc = read_rdsi_body(index, fp);
    if (rc == RDSI_SUCCESS) {
        rc = rdsi_validate_index(index, 0, NULL, 0);
    }
    if (rc != RDSI_SUCCESS) {
        free_rdsi_index(index);
        return rc;
    }

    *index_out = index;
    return RDSI_SUCCESS;
}