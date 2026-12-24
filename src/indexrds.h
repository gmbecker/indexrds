#ifndef INDEXRDS_H
#define INDEXRDS_H
#include <stdlib.h>
#ifndef _WIN32
// 64 bit file offsets on linux+mac
#define _FILE_OFFSET_BITS 64
#endif
#include <stdio.h>
#include <string.h>
#include <stdbool.h>

#include <stdint.h>
#include <zlib.h>
#include <ctype.h>

#ifdef _WIN32
#define RDSI_FSEEK(fp, off, whence) _fseeki64((fp), (int64_t)(off), (whence))
#define RDSI_FTELL(fp)              ((int64_t)_ftelli64((fp)))
#else
#define RDSI_FSEEK(fp, off, whence) fseeko((fp), (off_t)(off), (whence))
#define RDSI_FTELL(fp)              ((int64_t)ftello((fp)))
#endif

#define R_NO_REMAP
#include <Rinternals.h>

#define CURRENT_INDEX_VERS 1

// from src/main/serialize.c in R sources
/*
 * Administrative SXP values
 *
 * These macros define SXP "type" for specifying special object, such
 * as R_NilValue, or control information, like REFSXP or NAMESPACESXP.
 * The range of SXP types is limited to 5 bit by the current sxpinfo
 * layout, but just in case these values are placed at the top of the
 * 8 bit range.
 */

#define REFSXP            255
#define NILVALUE_SXP      254
#define GLOBALENV_SXP     253
#define UNBOUNDVALUE_SXP  252
#define MISSINGARG_SXP    251
#define BASENAMESPACE_SXP 250
#define NAMESPACESXP      249
#define PACKAGESXP        248
#define PERSISTSXP        247
/* the following are speculative--we may or may not need them soon */
#define CLASSREFSXP       246
#define GENERICREFSXP     245
#define BCREPDEF          244
#define BCREPREF          243
#define EMPTYENV_SXP	  242
#define BASEENV_SXP	  241

/* The following are needed to preserve attribute information on
   expressions in the constant pool of byte code objects. This is
   mainly for preserving source references attributes.  The original
   implementation of the sharing-preserving writing and reading of byte
   code objects did not account for the need to preserve attributes,
   so there is now a work-around using these SXP types to flag when
   the ATTRIB field has been written out. Object bits and S4 bits are
   still not preserved.  In the long run it might be better to change
   to a scheme in which all sharing is preserved and byte code objects
   don't need to be handled as a special case.  LT */
#define ATTRLANGSXP       240
#define ATTRLISTSXP       239

#define ALTREP_SXP	  238

// end from serialize.c

// Packed serialization flags bitfield helpers
// 8 bits
#define RDS_SXPTYPE(f) ((f) & 0xFFu)
// 1 bit
#define RDS_ISOBJ(f)   (((f) >> 8) & 1u)
// 1 bit
#define RDS_HASATTR(f) (((f) >> 9) & 1u)
// 1 bit
#define RDS_HASTAG(f)  (((f) >> 10) & 1u)
// 16 bits (gp / levels)
#define RDS_LEVELS(f)  (((f) >> 12) & 0xFFFFu)
// S4_OBJECT_MASK = 1 << 4 in gp/levels
#define RDS_ISS4(f)    ((RDS_LEVELS(f) & 0x10u) != 0)
// 24 bits, only if SXPTYPE == REFSXP
#define RDS_REF_IDX(f) ((f) >> 8)
// largest 1-based ref index that fits in a 4-byte inline REFSXP (24 bits)
#define RDS_REF_4B_CUTOFF (UINT32_MAX >> 8)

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

static inline const char *rds_type_to_sxpstr(uint32_t sxptype) {
    if (sxptype > 255u) return NULL;
    return RDS_SXPTYPE_TABLE[sxptype].name;
}

static inline uint32_t rds_sxptype_strlen(uint32_t sxptype) {
    if (sxptype > 255u) return 0;
    return RDS_SXPTYPE_TABLE[sxptype].len;
}

typedef enum {
    raw = 0,
    zran = 1, // zran-compatible
    bgzf = 2 // bgzf-compatible
} seek_mode_t;

typedef enum {
    A = 'A',
    X = 'X',
    B = 'B'
} serial_mode_t;

typedef enum {
    rda = 0,
    rds = 1
} rdsi_file_type_t;

typedef enum {
    RDSI_SUCCESS = 0,
    RDSI_READ_ERR = -1,
    RDSI_MEM_ERR = -2,
    RDSI_FORMAT_ERR = -3,
    RDSI_UNSUPPORTED_ERR = -4,
    RDSI_UNKNOWN_ERR = -5,
    RDSI_WRITE_ERR = -6,
    RDSI_STALE_SIZE = -7,
    RDSI_STALE_MTIME = -8,
    RDSI_INTERNAL_ERR = -9,
    RDSI_STALE_FPRINT = -10,
    RDSI_INVALID_PATH = -11
} rdsi_return_t;

// assumes continuity 0, -1, -2, ..., -k
#define RDSI_N_ERRCODES 12 // needs updating whenever we add error codes!!!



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

static inline const char *rdsi_strerror(rdsi_return_t errcode) {
    if (errcode <= -1 * RDSI_N_ERRCODES || errcode > 0) {
        return "unknown error";
    }
    return RDSI_STRERR_TABLE[(uint32_t)(-errcode)];
}

typedef uint64_t offset;
#define RDSI_NO_IDX UINT32_MAX

#define ERR_BUFF_SIZE 256
// length cutoff for VECSXP/EXPRSXP - only capture names
// if the length (ie length of names) is less than this
#define INTERN_NAMES_CUTOFF 16000

typedef struct {
    rdsi_return_t err_code;
    offset fail_voffset;
    char msg[ERR_BUFF_SIZE];
} rdsi_error_t;


// Fixed head/tail window size (bytes) for CRC32 content fingerprinting
#define RDSI_FPRINT_BYTES 65536u

typedef struct {
    uint8_t magic[5];
    uint32_t index_version;
    seek_mode_t seek_mode;
    offset seek_table;
    uint64_t target_size; // to detect staleness
    int64_t target_mtime; // fast-path staleness check
    uint32_t target_crc;  // streaming CRC32 of head + tail min(target_size, RDSI_FPRINT_BYTES) bytes
    serial_mode_t serial_mode; 
    int32_t serial_format_vers;
    int32_t format_write_vers;
    int32_t min_read_vers;
    int32_t encod_str_bytes;
    uint8_t *encod_str; // encoding string length is encod_str_bytes
    uint32_t raw_header_nbytes; // exact RDS header bytes (excl. any RDA magic) for extraction
    uint8_t *raw_header;
    rdsi_file_type_t serial_type; // RDS/RData
    offset ref_table_offset;
    offset ref_event_table_offset;
    offset string_pool_offset;
    offset elt_table_offset;
    offset data_start_voffset;
    offset name_table_offset;
} rdsi_header_t;

typedef struct {
    offset str_pool_offset; // UINT64_MAX for nonstring
    offset ref_voffset; //into RDS file, UINT64_MAX for strings
    offset ref_end_voffset; // end voffset of ref item in RDS file
    int32_t str_nbytes; // -1 for nonstring
    uint8_t ref_kind;
    uint8_t _pad[3];
} rdsi_ref_row_t;
_Static_assert(sizeof(rdsi_ref_row_t) == 32, "rdsi_ref_row_t size mismatch");

typedef struct {
    uint32_t n_refs;
    uint32_t max_n_refs; //growable array size
    rdsi_ref_row_t *ref_table;
} rdsi_ref_table_t;

typedef struct {
    offset voffset;   // offset in RDS file
    uint32_t ref_idx; // 1-based index into the RDS file's ref table
    uint8_t nbytes;   // 4 or 8 for REFSXP uses; 0 for definitions. all other values bad.
    uint8_t is_def;   // 1 if it's an AddReadRef definition, 0 for REFSXP usage, no other cases possible
    uint8_t _pad[2];
} rdsi_ref_event_t;
_Static_assert(sizeof(rdsi_ref_event_t) == 16, "rdsi_ref_event_t size mismatch");

// this will always be strictly sorted by events[i].voffset
// due to read/index construction order.
// suitable for binary search on events[i].voffset whenever populated
typedef struct {
    uint32_t n_events;
    uint32_t max_n_events; // growable array size
    rdsi_ref_event_t *events;
} rdsi_ref_event_table_t;

typedef struct {
    offset start_voffset; // start of root obj in RDS
    offset body_end_voffset;
    offset attrib_end_voffset; // for slicing into the serialized object
    int64_t length; //XLENGTH - R_xlen_t is signed int64
    uint32_t packed_flags; // SEXPTYPE and flags for this object
    // all _idx fields use RDSI_NO_IDX as the none/not-applicable flag
    uint32_t first_attr_elt_idx;
    uint32_t n_attrib;
    uint32_t attr_tag_ref_idx;
    union {
        uint32_t first_names_idx; // container rows: start index in name_table
        uint32_t first_class_idx; // @class STRSXP attribute rows: start index in class_table
    };
    uint32_t n_kids;
    uint32_t first_elt_idx;
    uint32_t parent_idx;
} rdsi_elt_row_t;
_Static_assert(sizeof(rdsi_elt_row_t) == 64, "rdsi_elt_row_t size mismatch");

typedef struct {
    uint32_t n_elts; // total rows in elt table incl. 1 for root obj
    uint32_t max_n_elts; //growable array size
    // first in table is self object
    rdsi_elt_row_t *elt_table; // allocated to n_elts
} rdsi_elt_table_t;

typedef struct {
    offset str_offset; // of actual name content
    int32_t str_nbytes;
    uint8_t _pad[4];
} rdsi_name_row_t;
_Static_assert(sizeof(rdsi_name_row_t) == 16, "rdsi_name_row_t size mismatch");

typedef struct {
    uint32_t n_names;
    uint32_t max_n_names; //growable array size
    rdsi_name_row_t *name_table;
} rdsi_name_table_t;

typedef struct {
    int64_t pool_nbytes;
    int64_t max_pool_nbytes; //growable array size
    uint8_t *pool;
} rdsi_string_pool_t;

typedef struct {
    const char *ptr;
    int32_t len;
} rdsi_pool_slice_t;

typedef struct {
    seek_mode_t seek_mode;
    offset seek_row_bytes;
    offset n_seek_rows;
    offset max_n_seek_rows; //growable array size
    uint8_t *seek_data;
} rdsi_seek_table_t;

typedef struct {
    seek_mode_t mode;
    rdsi_file_type_t file_type;
    serial_mode_t serial_mode;
    char *filename;
    void *stream; // abstraction over file types
    offset pos;
    rdsi_return_t (*read)(void *stream, void *buf, uint64_t n); 
    rdsi_return_t (*skip)(void *stream, uint64_t n); 
    rdsi_return_t (*seek)(void *stream, offset pos);
    offset (*position)(void *stream);
    rdsi_return_t (*close)(void *stream);
} rdsi_input_t;


typedef struct  {
    uint32_t key;
    uint32_t nbytes;
    offset pool_offset;
} string_hash_row_t;

typedef struct {
    string_hash_row_t *hash_array;
    uint32_t cur_hashed;
    uint32_t max_hashed;
    
} string_hash_table_t;

typedef struct rdsi_index {
    rdsi_header_t header; 
    rdsi_seek_table_t seek_table;
    rdsi_ref_table_t ref_table;
    rdsi_ref_event_table_t ref_event_table;
    rdsi_elt_table_t elt_table;
    rdsi_name_table_t name_table;
    rdsi_name_table_t class_table; // class vector entries (rows point into shared string_pool)
    rdsi_string_pool_t string_pool;
    rdsi_error_t first_error; // first_error.err_code == RDSI_SUCCESS (0) means no error
    uint32_t names_ref_idx; // index in ref table for "names" (RDSI_NO_IDX if not seen)
    uint32_t class_ref_idx; // index in ref table for "class" (RDSI_NO_IDX if not seen)
    char *filename; // target RDS/RDA file path
    string_hash_table_t string_hash_table;
} rdsi_index_t;

#define RDSI_INSERT_HASH_ROW(slotvar, hash_tab, hash_row)  \
    do { \
        (slotvar) = (hash_row).key & ((hash_tab)->max_hashed - 1); \
        while ((hash_tab)->hash_array[(slotvar)].pool_offset != UINT64_MAX) \
            (slotvar) = ((slotvar) + 1) & ((hash_tab)->max_hashed - 1); \
        (hash_tab)->hash_array[(slotvar)] = (hash_row); \
        (hash_tab)->cur_hashed++; \
    } while (0)

#define STR_HASH_EMPTY_ROW ((string_hash_row_t) {.key = RDSI_NO_IDX, .pool_offset = UINT64_MAX, .nbytes = 0})

static inline rdsi_return_t grow_str_hash_tab(rdsi_index_t *index) {
    string_hash_table_t old_tab = index->string_hash_table;
    uint32_t newsize = old_tab.max_hashed == 0 ? 64 : old_tab.max_hashed * 2;
    string_hash_row_t *new_hash_arr = calloc(newsize, sizeof(string_hash_row_t));
    if (!new_hash_arr) {
        return RDSI_MEM_ERR;
    }
    for (uint32_t i = 0; i < newsize; i++) {
        new_hash_arr[i] = STR_HASH_EMPTY_ROW;
        
    }
    string_hash_table_t new_tab = { .hash_array = new_hash_arr, .cur_hashed = 0, .max_hashed = newsize };
    uint32_t insert_slot;
    for (uint32_t j = 0; j < old_tab.max_hashed; j++) {
        if (old_tab.hash_array[j].pool_offset != UINT64_MAX)
            RDSI_INSERT_HASH_ROW(insert_slot, &new_tab, old_tab.hash_array[j]);
    }
    free(index->string_hash_table.hash_array);
    index->string_hash_table = new_tab;
    return RDSI_SUCCESS;
}

static inline offset rdsi_hash_string(const char *str, uint32_t nbytes, offset next_pool_offset, rdsi_index_t *index) {
    rdsi_return_t failure;
    if (index->string_hash_table.max_hashed == 0) {
        failure = grow_str_hash_tab(index);
        if (failure) return UINT64_MAX;
    }
    uint32_t hkey = (uint32_t)crc32(0L, (const Bytef *)str, nbytes);
    uint32_t h_slot = (uint32_t)(hkey & (index->string_hash_table.max_hashed - 1));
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
            h_slot = (h_slot + 1) & (index->string_hash_table.max_hashed - 1);
        }
        // if the current h_slot is occupied its our string, return immediately
        if(hash_tab->hash_array[h_slot].pool_offset != UINT64_MAX) {
            return hash_tab->hash_array[h_slot].pool_offset;
        }
    }
    // check if we need to grow our hash array.
    // rule of thumb keep it < 70% filled, double size each time
    // the doubling is to do least-significant digit masking to get the
    // first slot we check easier (hkey & (size - 1))
    if ((double)hash_tab->cur_hashed/(double) hash_tab->max_hashed > .7) {
        failure = grow_str_hash_tab(index);
        if (failure) return UINT64_MAX;
    }
 
    // insert macro does its own probing so the fact that
    // above may have changed everything's address in the array
    // is not a problem
    RDSI_INSERT_HASH_ROW(h_slot, hash_tab, new_row);
    return index->string_hash_table.hash_array[h_slot].pool_offset;
}


rdsi_input_t *create_rdsi_stream(const char *filename, seek_mode_t file_type, offset zran_span);
void free_rdsi_input(rdsi_input_t *stream);

rdsi_return_t write_rdsi_file(rdsi_index_t *index, FILE *fp);
rdsi_return_t read_rdsi_file(FILE *fp, const char *target_filename, rdsi_index_t **index_out);

rdsi_index_t * build_rdsi_index(rdsi_input_t *stream);
void free_rdsi_index(rdsi_index_t *rdsi);
rdsi_return_t rdsi_index_freshness(const rdsi_index_t *index);
rdsi_return_t rdsi_check_index_stream(const rdsi_index_t *index, const rdsi_input_t *stream);
rdsi_return_t rdsi_check_freshness(const rdsi_index_t *index, const char *filename);

rdsi_return_t build_zran_index(const char *gzfile, rdsi_seek_table_t *seek_table);
rdsi_return_t build_bgzf_index(const char *bgzffile, rdsi_seek_table_t *seek_table);
rdsi_return_t read_zran(void *rdsi_in, void *out, offset n);
rdsi_return_t skip_zran(void *rdsi_in, offset n);
rdsi_return_t seek_zran(void *rdsi_in, offset target);
rdsi_return_t read_bgzf(void *rdsi_in, void *dest, offset nbytes);
rdsi_return_t skip_bgzf(void *rdsi_in, offset n);
rdsi_return_t seek_bgzf(void *rdsi_in, offset n);

rdsi_return_t read_u32(rdsi_input_t *stream, uint32_t *out);
rdsi_return_t read_i32(rdsi_input_t *stream, int32_t *out);
rdsi_return_t read_u64(rdsi_input_t *stream, uint64_t *out);
void decode_int32_block(void *buf, size_t n, serial_mode_t mode);
void decode_int64_block(void *buf, size_t n, serial_mode_t mode);
rdsi_return_t read_r_xlen_t(rdsi_input_t *stream, rdsi_index_t *rdsi, R_xlen_t *r_xlen_out);

offset rdsi_pool_reserve(rdsi_string_pool_t *pool, int64_t nbytes);
rdsi_return_t rdsi_pool_append(rdsi_string_pool_t *pool, const void *src, int64_t nbytes, offset *offset_out);
void rdsi_pool_free(rdsi_string_pool_t *pool);

#define ZRAN_WINDOW_SIZE (1024 * 32) // 32 KB
#define ZRAN_SPAN_SIZE (1024 * 1024) // 1 MB


typedef struct {
    FILE    *fp;
    z_stream strm;
    uint8_t  inbuf[16384]; //tunable
    uint8_t  window[ZRAN_WINDOW_SIZE]; //from RFC 1951
    offset totin;
    offset totout;
    rdsi_seek_table_t *seek_table;
    bool indexing;
    offset last_checkpoint_pos;
    offset span_size;
} zran_stream_t;

typedef struct {
    offset raw_offset;
    offset comp_offset;
} rdsi_seek_header_t;


typedef struct {
    rdsi_seek_header_t hdr;
    uint8_t bits;           // 0..7 leftover bits in previous compressed byte
    uint8_t _pad[7];        // force byte alignment
    uint8_t window[ZRAN_WINDOW_SIZE];  // 32 KiB LZ77 dictionary snapshot
} rdsi_zran_point_t;        // 32,792 B per checkpoint
_Static_assert(sizeof(rdsi_zran_point_t) == 32792, "rdsi_zran_point_t size mismatch");

typedef struct {
    rdsi_seek_header_t hdr;
} rdsi_bgzf_point_t;

#define BGZF_BLOCK_SIZE 65536

typedef struct {
    FILE    *fp;
    z_stream strm;
    uint8_t  inbuf[BGZF_BLOCK_SIZE];
    uint8_t  outbuf[BGZF_BLOCK_SIZE];
    offset block_comp_start; // start of current rds file block
    offset block_raw_start; // start of current voffset block
    offset next_raw_block; // start of next voffset block
    offset next_comp_block; // start of next rds file block
    offset out_pos;
    offset block_nbytes;
    rdsi_seek_table_t *seek_table;
    bool indexing;
} bgzf_stream_t;

// rdsipath maybe move to another header?

typedef enum {
  CHILD = 1,      // '/',
  DESCENDENT = 2 // '//',
} rdsipath_axis_t;
typedef enum {
  PATHEQUAL = 11,    // "=",
  PATHNEQUAL = 12,   // "!=",
  PATHGRTHAN = 13,   // ">",
  PATHLTHAN = 14,    // "<",
  PATHGEQTHAN = 15, // ">=",
  PATHLEQTHAN = 16,  // "<=",
  PATHPOS = 17,      // non-comparison predicate ([3])
  PATHEXIST = 18     // child name (num_ats==0) or @attr (num_ats==1) exists
} rdsipath_pred_type_t;
typedef enum {
  PATHAND = 21, // "and",
  PATHOR = 22,  // "or",

  NO_CHAIN = 0
} rdsipath_chain_type_t;

typedef enum {
  // value/match types
  STRINGVAL = 32, // "foo" or 'foo'
  NUMVAL = 33,    // 64bit signed integer 123 (possibly or float in future)
  BOOLVAL = 34,   // boolean (0/1, or TRUE/FALSE in future)
  NO_VALUE = 35,  // placeholder for no value (predicates that don't use one)
} rdsipath_value_type_t;

typedef struct {
  rdsipath_value_type_t type;
  offset start;
  offset len;
  int64_t num_val;

} rdsipath_value_t;

typedef enum {
  RDSI_NO_NAME = 40, // for use in positional predicates
  RDSI_NAME = 41,    // named match (see num_ats and quote_char on rdsipath_name_t)
  RDSI_WILDCARD = 42,
  RDSI_PARENT = 43,  // ..
  RDSI_HERE = 44,    // .
  RDSI_BADNAME = -1
} rdsipath_name_type_t;

typedef struct {
  rdsipath_name_type_t type;
  offset start;
  offset len;
  uint8_t num_ats;
  uint8_t quote_char;
} rdsipath_name_t;

typedef enum {
    PRED_NOT_COMPARABLE = -99,
    // numeric valued
    PRED_LENGTH = 100,
    PRED_N_KIDS = 101,
    PRED_N_ATTRIB = 102,
    PRED_NBYTES = 103,
    // new numeric index fields to be added here
    // when supported
    // PRED_ATTRIB_NUM = 110,
// -----------------------------
    // boolean (currently numeric-> 0/1)
    PRED_IS_OBJ = 120,
    PRED_IS_S4 = 121,
    // new boolean index fields to be added here
    // when supported
    // PRED_ATTRIB_BOOL = 130,
// -----------------------------
    // string valued
    PRED_TYPE = 140,
    PRED_CLASS = 141,
    // new string valued index fields to be added here
    // when supported
    // PRED_ATTRIB_STR = 150,
    PRED_NONE = 0
} rdsi_pred_cmp_t;


static inline rdsipath_value_type_t pred_cmp_to_valtype(rdsi_pred_cmp_t cmp) {
    rdsipath_value_type_t ret = NO_VALUE;
    if (cmp >= 140) {
        ret = STRINGVAL;
    } else if (cmp >= 120) {
        ret = BOOLVAL;
    } else if (cmp >= 100) {
        ret = NUMVAL;
    }
    return ret;
}

typedef struct {
  rdsipath_name_t lhs;
  rdsipath_pred_type_t op;
  rdsipath_value_t rhs;
  rdsipath_chain_type_t chain_op;
  rdsi_pred_cmp_t cmp_field;
} rdsipath_predicate_t;

typedef struct rdsipath_step {
  offset first_tok_offset;
  rdsipath_axis_t axis;
  rdsipath_name_t name;
  uint32_t n_predicates;
  offset first_pred_offset;
  offset parent_idx; // UINT64_t for no parent
} rdsipath_step_t;

typedef struct rdsipath {
  char *stream;
  offset curpos;
  offset max_pos;
  uint32_t nsteps;
  uint32_t max_steps;
  rdsipath_step_t *step_table;
  rdsipath_predicate_t *pred_table;
  uint32_t npreds;
  uint32_t max_npred;
} rdsipath_stream_t;

typedef struct {
    uint32_t max_elts;
    uint32_t n_elts;
    uint32_t *elt_idxs;  // indices into index->elt_table (RDSI_NO_IDX = tombstone)
} rdsi_matchset_t;

rdsipath_stream_t *rdsipath_stream_init_n(const char *path_str, size_t path_len);
rdsipath_stream_t *rdsipath_stream_init(const char *path_str);
rdsi_return_t rdsipath_parse(rdsipath_stream_t *stream);
void rdsipath_free_stream(rdsipath_stream_t *stream);
rdsi_return_t apply_rdsipath(rdsi_index_t *index, const char *path_str,
                             rdsi_matchset_t *ms_out);
rdsi_return_t find_top_level_ors(const char *path, uint32_t *out, uint32_t *n_out);

typedef enum {
  REDIR_FILE_BYTES = 1,
  REDIR_LITERAL = 2,
  BAD_REDIR = -1
} rdsi_redirect_type_t;

typedef struct {
  rdsi_redirect_type_t redir_type;
  offset offset; // true file offset or literal-pool offset, dep on redir_type
  offset nbytes;
} rdsi_redir_block_t;

typedef struct {
  rdsi_redir_block_t *redir_blocks;
  uint32_t n_blocks;
  uint32_t max_blocks;
} rdsi_redirect_plan_t;

typedef struct {
  rdsi_redirect_plan_t *plan;
  offset cur_offset_in_block;
  size_t curblock_idx;
  rdsi_string_pool_t lit_pool;
  offset file_pos; // the **uncompressed** file position
  rdsi_input_t *stream;
} rdsi_extractor_t;

void rdsi_set_seek_table(rdsi_index_t *index, rdsi_input_t *stream);
rdsi_return_t init_extractor(rdsi_index_t *index, rdsi_input_t *stream,
                             uint32_t elt_idx, rdsi_extractor_t *extractor);
rdsi_return_t rdsi_read_redir_stream(rdsi_extractor_t *extractor, uint8_t *out,
                                     size_t nbytes, size_t *n_read_out);
rdsi_return_t rdsi_write_subobj_file(rdsi_extractor_t *extractor,
                                     const char *fname);
rdsi_return_t rdsi_all_elt_paths(rdsi_index_t *index, rdsi_string_pool_t *pool_out);
int format_elt_label(const rdsi_index_t *index, uint32_t elt_idx,
                     bool path_style, char *buf, size_t buf_cap);
rdsi_return_t str_lite_index(rdsi_index_t *index, uint32_t elt_idx,
                             uint32_t max_depth, uint32_t max_kids,
                             rdsi_string_pool_t *out);
rdsi_return_t str_lite_rdsipath(rdsi_index_t *index, const char *rdsipath,
                                uint32_t max_depth, uint32_t max_kids,
                                rdsi_string_pool_t *out);
void free_extractor(rdsi_extractor_t *extractor);
rdsi_return_t rdsi_extract_atomic_data(rdsi_index_t *index, rdsi_input_t *stream, offset elt_idx, offset idx_in_data, offset vec_elts_to_read, void *buff, offset *nbytes_buff);

typedef struct {
    const char *name;
    uint32_t name_bytes;
    rdsi_pred_cmp_t id;
} rdsi_pred_comparable_t;

// these are the only things that can be used in comparison predicates
// because we track them in the index. Existence checking with @name is always
// fine.
// TODO add class, dim, once the indexer captures their *values*
// rather than just their presence, as it does for all attributes
#define RDSI_MAKE_COMPARABLE_PRED(str, id) {(str), sizeof(str) - 1, (id)}
static const rdsi_pred_comparable_t COMPARABLE_PRED_NAMES[] = {
    RDSI_MAKE_COMPARABLE_PRED("length", PRED_LENGTH),
    RDSI_MAKE_COMPARABLE_PRED("type", PRED_TYPE),
    RDSI_MAKE_COMPARABLE_PRED("class", PRED_CLASS),
    RDSI_MAKE_COMPARABLE_PRED("n_kids", PRED_N_KIDS),
    RDSI_MAKE_COMPARABLE_PRED("n_attrib", PRED_N_ATTRIB),
    RDSI_MAKE_COMPARABLE_PRED("nbytes", PRED_NBYTES),
    RDSI_MAKE_COMPARABLE_PRED("is_obj", PRED_IS_OBJ),
    RDSI_MAKE_COMPARABLE_PRED("is_s4", PRED_IS_S4)
};

static inline rdsi_pred_cmp_t str_to_pred_cmp(const char *str, size_t len){
    size_t n = sizeof(COMPARABLE_PRED_NAMES)/sizeof(COMPARABLE_PRED_NAMES[0]);
    for(size_t i = 0; i < n; i++){
        if(COMPARABLE_PRED_NAMES[i].name_bytes == len && 
        strncmp(str, COMPARABLE_PRED_NAMES[i].name, len)== 0) return COMPARABLE_PRED_NAMES[i].id;
    }
    return PRED_NOT_COMPARABLE;
}

// inflect is inflection point where it changes from doubling to x1.2
static inline void *rdsi_grow_array(void *array, uint64_t curused, uint64_t curmax,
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
    if (eltsize == 0 || newmax > (uint64_t) (SIZE_MAX / eltsize)) {
        *err_out = RDSI_UNSUPPORTED_ERR;
        return array;
    }
    void *new_array = realloc(array, (size_t) (newmax * eltsize));
    if (!new_array) {
        *err_out = RDSI_MEM_ERR;
        return array;
    }
    *newmax_out = newmax;
    *err_out = RDSI_SUCCESS;
    return new_array;
}

// Returns the uncompressed byte offset of element 0 for a vector SEXP
// (4-byte packed_flags + 4-byte int32 length, or + 12-byte long-vector R_xlen_t).
static inline offset rdsi_vector_payload_start(rdsi_elt_row_t elt_row) {
    return elt_row.start_voffset + ((elt_row.length > INT32_MAX) ? 16u : 8u);
}

// maybe add more contiguous block-in-rds types here later
#define RDSI_ATOMIC_EXTRACTABLE(type) ((type) == INTSXP || (type) == LGLSXP || (type) == REALSXP)

static inline uint32_t rdsi_atomic_elt_size(int sexptype) {
  switch(sexptype) {
    case INTSXP: return sizeof(int);
    case LGLSXP: return sizeof(int);
    case REALSXP: return sizeof(double);
    default: return UINT32_MAX;
  }
  return UINT32_MAX; //never reached
}

static inline bool rdsi_valid_idx_0base(uint32_t idx, uint32_t n) {
    return idx != RDSI_NO_IDX && idx < n;
}

static inline bool rdsi_valid_idx_1base(uint32_t idx, uint32_t n) {
    return idx != RDSI_NO_IDX && idx > 0 && idx <= n;
}

static inline bool rdsi_valid_pool_slice(offset pool_off, int32_t nbytes,
                                      int64_t pool_nbytes) {
    if (pool_off == UINT64_MAX || nbytes < 0 || pool_nbytes < 0)
        return false;
    uint64_t pool_sz = (uint64_t)pool_nbytes;
    return pool_off <= pool_sz && (uint64_t)nbytes <= pool_sz - pool_off;
}

// Caller must ensure index != NULL, elt_idx is valid (0-based), and
// elt_row.attr_tag_ref_idx is valid (1-based) in index->ref_table.
static inline rdsi_pool_slice_t rdsi_lookup_attr_name(const rdsi_index_t *index,
                                                      uint32_t elt_idx) {
    rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
    rdsi_ref_row_t tag_ref =
        index->ref_table.ref_table[elt_row.attr_tag_ref_idx - 1];
    if (tag_ref.str_nbytes <= 0 ||
        !rdsi_valid_pool_slice(tag_ref.str_pool_offset, tag_ref.str_nbytes,
                               index->string_pool.pool_nbytes))
        return (rdsi_pool_slice_t){NULL, 0};
    return (rdsi_pool_slice_t){
        (const char *)(index->string_pool.pool + tag_ref.str_pool_offset),
        tag_ref.str_nbytes};
}

// Caller must ensure index != NULL, elt_idx is valid (0-based), and
// elt_row.parent_idx is valid (0-based) in index->elt_table.
static inline rdsi_pool_slice_t rdsi_lookup_elt_name(const rdsi_index_t *index,
                                                     uint32_t elt_idx) {
    rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
    rdsi_elt_row_t parent_row = index->elt_table.elt_table[elt_row.parent_idx];
    if (parent_row.first_names_idx == RDSI_NO_IDX ||
        parent_row.first_elt_idx == RDSI_NO_IDX ||
        elt_idx < parent_row.first_elt_idx)
        return (rdsi_pool_slice_t){NULL, 0};
    uint32_t name_idx =
        parent_row.first_names_idx + (elt_idx - parent_row.first_elt_idx);
    if (!rdsi_valid_idx_0base(name_idx, index->name_table.n_names))
        return (rdsi_pool_slice_t){NULL, 0};
    rdsi_name_row_t name_row = index->name_table.name_table[name_idx];
    if (name_row.str_nbytes <= 0 ||
        !rdsi_valid_pool_slice(name_row.str_offset, name_row.str_nbytes,
                               index->string_pool.pool_nbytes))
        return (rdsi_pool_slice_t){NULL, 0};
    return (rdsi_pool_slice_t){
        (const char *)(index->string_pool.pool + name_row.str_offset),
        name_row.str_nbytes};
}

// Caller must ensure index != NULL and elt_idx is valid (0-based) in index->elt_table.
// Returns pointer into index->class_table.name_table and writes element count to *n_out,
// or returns NULL with *n_out = 0 if the element has no interned @class STRSXP attribute.
static inline const rdsi_name_row_t *rdsi_lookup_elt_class(const rdsi_index_t *index,
                                                           uint32_t elt_idx,
                                                           uint32_t *n_out) {
    if (n_out) *n_out = 0;
    if (index->class_ref_idx == RDSI_NO_IDX) return NULL;
    rdsi_elt_row_t elt_row = index->elt_table.elt_table[elt_idx];
    if (elt_row.n_attrib == 0 || elt_row.first_attr_elt_idx == RDSI_NO_IDX)
        return NULL;
    for (uint32_t k = 0; k < elt_row.n_attrib; k++) {
        uint32_t attr_idx = elt_row.first_attr_elt_idx + k;
        if (!rdsi_valid_idx_0base(attr_idx, index->elt_table.n_elts))
            return NULL;
        rdsi_elt_row_t attr_row = index->elt_table.elt_table[attr_idx];
        if (attr_row.attr_tag_ref_idx != index->class_ref_idx)
            continue;
        if (RDS_SXPTYPE(attr_row.packed_flags) != STRSXP ||
            attr_row.first_class_idx == RDSI_NO_IDX || attr_row.length <= 0 ||
            attr_row.length > (int64_t)index->class_table.n_names)
            return NULL;
        uint32_t n = (uint32_t)attr_row.length;
        if ((uint64_t)attr_row.first_class_idx + n > index->class_table.n_names)
            return NULL;
        if (n_out) *n_out = n;
        return index->class_table.name_table + attr_row.first_class_idx;
    }
    return NULL;
}

#define RDSI_MAX_FOR_TYPE(x) _Generic((x), \
    uint32_t: (uint64_t) UINT32_MAX - 1, \
    int64_t:  (uint64_t) INT64_MAX, \
    uint64_t: UINT64_MAX - 1)

// grow array if needed to fit req new entries. populates err (RDSI_SUCCESS or
//  RDSI_MEM_ERR or RDSI_UNSUPPORTED_ERR,  if realloc fails or would be too large,
// respectively).
// does NOT return on error
// growth is doubling up to inflect, then adds 20%
// array ptr, current used, current allocation, new count, inflection point, rdsi_return_t err var
// **if reallocation succeeds** array ptr and curmax value are updated as side effects
// supports uint32_t, int64_t, and uint64_t curmax types via C11 _Generic
#define RDSI_MAYBE_GROW(array, curused, curmax, req, inflect, err) do { \
    uint64_t _rdsi_newmax = (uint64_t) (curmax); \
    (array) = rdsi_grow_array((array), (uint64_t) (curused), (uint64_t) (curmax), \
                              (uint64_t) (req), sizeof(*(array)), (uint64_t) (inflect), \
                              RDSI_MAX_FOR_TYPE(curmax), &_rdsi_newmax, &(err)); \
    if ((err) == RDSI_SUCCESS) (curmax) = _rdsi_newmax; \
} while (0)

rdsi_return_t rdsi_ok_or_fail(offset voffset, rdsi_index_t *index, rdsi_return_t code, const char *msg);


//////////////////////////////////////////////////////////////////
// Early Return Convenience Macros                              //
//                                                              //
// Token meanings:                                              //
// RET_ON_ERR - return (expr)'s value immediately on error      //
// FREE - free and nullify ptr on error before returning        //
// LOG - capture stream position in posvar before evaluating    //
//        expr and on error, log error in index->first_error if //
//        it's currently empty.                                 //
//                                                              //
// Macro names can be read as sentences of the above tokens     //
// and the behaviors occur in token order (left to right).      //
//////////////////////////////////////////////////////////////////

// capture stream position in posvar, then attempt expr.
// (that must return rdsi_return_t). On failure, capture
// the error and its stream position in idx->first_error
//  **if it is currently empty**.
// On error ptr is freed and set to NULL.
#define RDSI_LOG_FREE_RET_ON_ERR(posvar, strm, idx, expr, msg, ptr) do { \
    (posvar) = (strm)->position(strm); \
    rdsi_return_t _rdsi_err = rdsi_ok_or_fail((posvar), (idx), (expr), (msg)); \
    if (_rdsi_err != RDSI_SUCCESS) { free(ptr); (ptr) = NULL; return _rdsi_err; } \
} while (0)

// as above without the free-on-error aspect.
#define RDSI_LOG_RET_ON_ERR(posvar, strm, idx, expr, msg) do { \
    (posvar) = (strm)->position(strm); \
    rdsi_return_t _rdsi_err = rdsi_ok_or_fail((posvar), (idx), (expr), (msg)); \
    if (_rdsi_err != RDSI_SUCCESS) { return _rdsi_err; } \
} while (0)

// given ptr and fail (rdsi_return_t var name or value),
// if fail != RDSI_SUCCESS, free ptr and set it to NULL
// then return fail from the calling function.
#define RDSI_FREE_RET_ON_ERR(ptr, fail) do { \
    rdsi_return_t _rdsi_f = (fail); \
    if (_rdsi_f != RDSI_SUCCESS) { free(ptr); (ptr) = NULL; return _rdsi_f; } \
} while (0)

// if expr != RDSI_SUCCESS, return its rdsi_return_t error code
// without recording into an index.
#define RDSI_RET_ON_ERR(expr) do { \
    rdsi_return_t _rdsi_f = (expr); \
    if (_rdsi_f != RDSI_SUCCESS) { return _rdsi_f; } \
} while (0)

#endif // INDEXRDS_H
