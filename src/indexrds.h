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
#include <sys/stat.h>
#include <zlib.h>
#include <lzma.h>
#include <ctype.h>

#ifdef _WIN32
typedef struct __stat64 rdsi_stat_t;
#define RDSI_FSEEK(fp, off, whence) _fseeki64((fp), (int64_t)(off), (whence))
#define RDSI_FTELL(fp)              ((int64_t)_ftelli64((fp)))
#define RDSI_STAT(path, st_ptr)     _stat64((path), (st_ptr))
#define RDSI_FSTAT(fp, st_ptr)      _fstat64(_fileno(fp), (st_ptr))
#else
typedef struct stat rdsi_stat_t;
#define RDSI_FSEEK(fp, off, whence) fseeko((fp), (off_t)(off), (whence))
#define RDSI_FTELL(fp)              ((int64_t)ftello((fp)))
#define RDSI_STAT(path, st_ptr)     stat((path), (st_ptr))
#define RDSI_FSTAT(fp, st_ptr)      fstat(fileno(fp), (st_ptr))
#endif

/* =========================================================================
 * 1. R / SEXP Definitions
 * ========================================================================= */

#define R_NO_REMAP
#include <Rinternals.h>

// --- Macros ---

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
#define EMPTYENV_SXP      242
#define BASEENV_SXP       241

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

#define ALTREP_SXP        238

// end from serialize.c

// Packed serialization flags bitfield helpers
// 8 bits
#define RDS_SXPTYPE(f) ((f) & 0xFFu)
// 1 bit
#define RDS_ISOBJ(f)   (((f) >> 8) & 1u)
// 1 bit
#define RDS_HASATTR(f) (((f) >> 9) & 1u)
#define SET_HASATTR(val, hdr) do { \
    (hdr) = ((hdr) & ~(1u << 9)) | ((uint32_t)((val) ? 1u : 0u) << 9); \
} while (0)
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

// maybe add more contiguous block-in-rds types here later
#define RDSI_ATOMIC_EXTRACTABLE(type) ((type) == INTSXP || (type) == LGLSXP || (type) == REALSXP \
                                    || (type) == CPLXSXP || (type) == RAWSXP)

// --- Forward Declarations ---

const char *rds_type_to_sxpstr(uint32_t sxptype);
uint32_t rds_sxptype_strlen(uint32_t sxptype);
uint32_t rdsi_atomic_elt_size(int sexptype);


/* =========================================================================
 * 2. Error Codes & Early Return Convenience Macros
 * ========================================================================= */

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

//////////////////////////////////////////////////////////////////
// Early Return Convenience Macros                              //
//                                                              //
// Token meanings:                                              //
// RET_ON_ERR - return (expr)'s value immediately on error      //
// FREE - free and nullify ptr on error before returning        //
// LOG - capture stream position in posvar before evaluating    //
//        expr and on error, log error in index->first_error if //
//        it's currently empty.                                 //
// LOGF - as LOG, with printf-style format string + varargs.    //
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

// as RDSI_LOG_RET_ON_ERR, with printf-style format string + varargs.
#define RDSI_LOGF_RET_ON_ERR(posvar, strm, idx, expr, ...) do { \
    (posvar) = (strm)->position(strm); \
    rdsi_return_t _rdsi_err = (expr); \
    if (_rdsi_err != RDSI_SUCCESS) { return rdsi_failf((posvar), (idx), _rdsi_err, __VA_ARGS__); } \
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

// --- Forward Declarations ---

const char *rdsi_strerror(rdsi_return_t errcode);


/* =========================================================================
 * 3. Core Index & Stream Machinery
 * ========================================================================= */

// --- Types, Enums & Structs ---
// (Fixed buffer-size constants required by struct member array dimensions
//  are kept immediately above the structs that use them.)

// Maximum number of open extraction streams kept warm across rdsi_index_t handles
// (override at compile time with -DRDSI_ACTIVE_STREAM_POOL_SIZE=<N>)
#ifndef RDSI_ACTIVE_STREAM_POOL_SIZE
#define RDSI_ACTIVE_STREAM_POOL_SIZE 8
#endif

// we record a seek checkpoint every STRSXP_CHKPT_STRIDE elements
// or every STRSXP_CHKPT_BYTES bytes of STRSXPs during indexing,
// minimum of 1 chkpt per non-empty SEXP
#define STRSXP_CHKPT_STRIDE 10000
#define STRSXP_CHKPT_BYTES (256 * 1024)

typedef uint64_t offset;

typedef enum {
    raw = 0,
    zran = 1, // zran-compatible
    bgzf = 2, // bgzf-compatible
    bzip2 = 3,
    xz = 4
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

#define ERR_BUFF_SIZE 256

typedef struct {
    rdsi_return_t err_code;
    offset fail_voffset;
    char msg[ERR_BUFF_SIZE];
} rdsi_error_t;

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

#define RDSI_REF_SYM_SYNTH 1u

typedef struct {
    offset str_pool_offset; // UINT64_MAX for nonstring
    offset ref_voffset; //into RDS file, UINT64_MAX for strings
    offset ref_end_voffset; // end voffset of ref item in RDS file
    int32_t str_nbytes; // -1 for nonstring
    uint8_t ref_kind;
    uint8_t sym_flags;      // RDSI_REF_SYM_SYNTH if wire bytes reconstructible from string_pool + char_levels
    uint16_t char_levels;   // (char_flags >> 12) for SYMSXP CHARSXP
} rdsi_ref_row_t;
_Static_assert(sizeof(rdsi_ref_row_t) == 32, "rdsi_ref_row_t size mismatch");

typedef struct {
    uint32_t n_used;
    uint32_t n_alloc;
} rdsi_table_extent_t;

typedef struct {
    rdsi_table_extent_t extent;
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
    rdsi_table_extent_t extent;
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
    rdsi_table_extent_t extent; // total rows in elt table incl. 1 for root obj
    // first in table is self object
    rdsi_elt_row_t *elt_table; // allocated to extent.n_alloc
} rdsi_elt_table_t;

typedef struct {
    offset str_offset; // of actual name content
    int32_t str_nbytes;
    uint32_t dup_name_pos; // 0 if unique among siblings; 1..k for 1st..kth duplicate
} rdsi_name_row_t;
_Static_assert(sizeof(rdsi_name_row_t) == 16, "rdsi_name_row_t size mismatch");

typedef struct {
    rdsi_table_extent_t extent;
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
    FILE *fp;     // owned by rdsi_input_t; closed in free_rdsi_input()
    void *stream; // codec state (NULL for raw); freed in free_rdsi_input()
    offset pos;
    rdsi_return_t (*read)(void *stream, void *buf, uint64_t n);
    rdsi_return_t (*skip)(void *stream, uint64_t n);
    rdsi_return_t (*seek)(void *stream, offset pos);
    offset (*position)(void *stream);
    rdsi_return_t (*close)(void *stream);
} rdsi_input_t;

typedef struct {
    uint32_t key;
    uint32_t nbytes;
    offset pool_offset;
} string_hash_row_t;

typedef struct {
    string_hash_row_t *hash_array;
    rdsi_table_extent_t hashes;
} string_hash_table_t;

typedef struct {
    offset *offsets;        // length == n_slots; UINT64_MAX = uncached
    uint32_t *nbytes;       // length == n_slots
    uint32_t n_slots;       // allocated slot count (0 until first cache use)
    rdsi_string_pool_t pool;
} rdsi_ref_cache_t;

// these are the same but its a nighmare to do the field tracking
// accross the two different cases (strsxp lookup against voffset -> array idx,
// charsxp lookup against pos -> voffset)
typedef struct {
    offset voffset;
    offset pos_in_strsxp;
} strsxp_lookup_t;

typedef struct {
    offset pos_in_string;
    offset voffset;
} charsxp_lookup_t;

typedef struct {
    rdsi_seek_table_t strsxp_registry;
    rdsi_seek_table_t charsxp_chkpts;
} rdsi_strsxp_lookup_t;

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
    rdsi_ref_cache_t ref_cache; // in-memory lazy cache of small self-contained ref definitions
    uint16_t stream_pool_size; // resetable size of open stream (ie file descriptor) pool
    rdsi_input_t *active_stream; // lazily opened reusable extraction stream (O(1) LRU pool)
    struct rdsi_index *stream_prev;
    struct rdsi_index *stream_next;
    rdsi_strsxp_lookup_t strsxp_lookup;
} rdsi_index_t;

typedef struct {
    rdsi_index_t *open_index_pool;
    rdsi_table_extent_t index_pool_extent;
};

// --- Macros ---

#define CURRENT_INDEX_VERS 1

#define RDSI_NO_IDX UINT32_MAX

// length cutoff for VECSXP/EXPRSXP - only capture names
// if the length (ie length of names) is less than this
#define INTERN_NAMES_CUTOFF 16000

// Fixed head/tail window size (bytes) for CRC32 content fingerprinting
#define RDSI_FPRINT_BYTES 65536u

#define RDSI_MAX_FOR_TYPE(x) _Generic((x), \
    uint32_t: (uint64_t) UINT32_MAX - 1, \
    int64_t:  (uint64_t) INT64_MAX, \
    uint64_t: UINT64_MAX - 1)

// Raw grow macro for non-uint32_t tables (e.g. int64_t string_pool).
// Prefer RDSI_MAYBE_GROW with rdsi_table_extent_t for standard tables.
#define RDSI_MAYBE_GROW_RAW(array, curused, curmax, req, inflect, err) do { \
    uint64_t _rdsi_newmax = (uint64_t) (curmax); \
    (array) = rdsi_grow_array((array), (uint64_t) (curused), (uint64_t) (curmax), \
                              (uint64_t) (req), sizeof(*(array)), (uint64_t) (inflect), \
                              RDSI_MAX_FOR_TYPE(curmax), &_rdsi_newmax, &(err)); \
    if ((err) == RDSI_SUCCESS) (curmax) = _rdsi_newmax; \
} while (0)

// grow array if needed to fit req new entries. populates err (RDSI_SUCCESS or
//  RDSI_MEM_ERR or RDSI_UNSUPPORTED_ERR,  if realloc fails or would be too large,
// respectively).
// does NOT return on error
// growth is doubling up to inflect, then adds 20%
// array ptr, rdsi_table_extent_t, new count, inflection point, rdsi_return_t err var
// **if reallocation succeeds** array ptr and extent.n_alloc are updated as side effects
#define RDSI_MAYBE_GROW(array, extent, req, inflect, err) \
    RDSI_MAYBE_GROW_RAW((array), (extent).n_used, (extent).n_alloc, (req), (inflect), (err))

// Grow array by 1 if needed, append val, and increment extent.n_used.
// On error, err is set and array / extent.n_used are left unchanged.
#define RDSI_TABLE_PUSH(array, extent, val, inflect, err) do { \
    RDSI_MAYBE_GROW((array), (extent), 1, (inflect), (err)); \
    if ((err) == RDSI_SUCCESS) { \
        (array)[(extent).n_used] = (val); \
        (extent).n_used += 1; \
    } \
} while (0)

// --- Inline Functions ---

static inline uint16_t decode_u16_le(const uint8_t b[2]) {
    return (uint16_t)b[0] | ((uint16_t)b[1] << 8);
}

static inline uint32_t decode_u32_le(const uint8_t b[4]) {
    return  (uint32_t)b[0]        | ((uint32_t)b[1] <<  8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static inline uint32_t decode_u32_be(const uint8_t b[4]) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] <<  8) |  (uint32_t)b[3];
}

static inline uint64_t decode_u64_be(const uint8_t b[8]) {
    return ((uint64_t)b[0] << 56) | ((uint64_t)b[1] << 48) |
           ((uint64_t)b[2] << 40) | ((uint64_t)b[3] << 32) |
           ((uint64_t)b[4] << 24) | ((uint64_t)b[5] << 16) |
           ((uint64_t)b[6] <<  8) |  (uint64_t)b[7];
}

// --- Forward Declarations ---

// Errors & growable arrays
rdsi_return_t rdsi_failf(offset fail_voffset, rdsi_index_t *index, rdsi_return_t code, const char *fmt, ...);
rdsi_return_t rdsi_ok_or_fail(offset voffset, rdsi_index_t *index, rdsi_return_t code, const char *msg);
// inflect is inflection point where it changes from doubling to x1.2
void *rdsi_grow_array(void *array, uint64_t curused, uint64_t curmax,
                      uint64_t n_new, size_t eltsize, uint64_t inflect,
                      uint64_t max_allowed, uint64_t *newmax_out,
                      rdsi_return_t *err_out);

// Bounds checks, pool & index lookups
bool rdsi_valid_idx_0base(uint32_t idx, uint32_t n);
bool rdsi_valid_idx_1base(uint32_t idx, uint32_t n);
bool rdsi_valid_pool_slice(offset pool_off, int32_t nbytes, int64_t pool_nbytes);

offset rdsi_pool_reserve(rdsi_string_pool_t *pool, int64_t nbytes);
rdsi_return_t rdsi_pool_append(rdsi_string_pool_t *pool, const void *src, int64_t nbytes, offset *offset_out);
void rdsi_pool_free(rdsi_string_pool_t *pool);

offset rdsi_hash_string(const char *str, uint32_t nbytes, offset next_pool_offset, rdsi_index_t *index);

// Caller must ensure index != NULL, elt_idx is valid (0-based), and
// elt_row.attr_tag_ref_idx is valid (1-based) in index->ref_table.
rdsi_pool_slice_t rdsi_lookup_attr_name(const rdsi_index_t *index, uint32_t elt_idx);

// Caller must ensure index != NULL, elt_idx is valid (0-based), and
// elt_row.parent_idx is valid (0-based) in index->elt_table.
rdsi_pool_slice_t rdsi_lookup_elt_name(const rdsi_index_t *index, uint32_t elt_idx, uint32_t *dup_pos_out);

// Caller must ensure index != NULL and elt_idx is valid (0-based) in index->elt_table.
// Returns pointer into index->class_table.name_table and writes element count to *n_out,
// or returns NULL with *n_out = 0 if the element has no interned @class STRSXP attribute.
const rdsi_name_row_t *rdsi_lookup_elt_class(const rdsi_index_t *index,
                                            uint32_t elt_idx,
                                            uint32_t *n_out);

// Index & .rdsi file lifecycle
rdsi_input_t *create_rdsi_stream(const char *filename, seek_mode_t file_type, offset zran_span);
void free_rdsi_input(rdsi_input_t *stream);
rdsi_input_t *rdsi_acquire_stream(rdsi_index_t *index);
void rdsi_close_stream(rdsi_index_t *index);

rdsi_index_t *build_rdsi_index(rdsi_input_t *stream);
void free_rdsi_index(rdsi_index_t *index);

rdsi_return_t write_rdsi_file(rdsi_index_t *index, FILE *fp);
rdsi_return_t read_rdsi_file(FILE *fp, const char *target_filename, rdsi_index_t **index_out);
rdsi_return_t rdsi_validate_index(const rdsi_index_t *index, offset max_voffset,
                                  char *err_msg, size_t err_msg_size);

rdsi_return_t rdsi_index_freshness(const rdsi_index_t *index);
rdsi_return_t rdsi_check_index_stream(const rdsi_index_t *index, const rdsi_input_t *stream);
rdsi_return_t rdsi_check_freshness(const rdsi_index_t *index, const char *filename);

// Stream readers & integer decoding
rdsi_return_t read_u32(rdsi_input_t *stream, uint32_t *out);
rdsi_return_t read_i32(rdsi_input_t *stream, int32_t *out);
void decode_int32_block(void *buf, size_t n, serial_mode_t mode);
void decode_int64_block(void *buf, size_t n, serial_mode_t mode);
rdsi_return_t read_r_xlen_t(rdsi_input_t *stream, rdsi_index_t *index, R_xlen_t *r_xlen_out);


/* =========================================================================
 * 4. RDSIPath Parsing & Query Execution Machinery
 * ========================================================================= */

// --- Enums & Structs ---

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

typedef struct {
  rdsipath_name_t lhs;
  rdsipath_pred_type_t op;
  rdsipath_value_t rhs;
  rdsipath_chain_type_t chain_op;
  rdsi_pred_cmp_t cmp_field;
} rdsipath_predicate_t;

typedef struct rdsipath_step {
  rdsipath_axis_t axis;
  offset first_name_offset;
  uint32_t n_names;
  uint32_t n_predicates;
  offset first_pred_offset;
} rdsipath_step_t;

typedef struct rdsipath {
  char *stream;
  offset curpos;
  offset max_pos;
  rdsipath_step_t *step_table;
  rdsi_table_extent_t steps;
  rdsipath_name_t *name_table;
  rdsi_table_extent_t names;
  rdsipath_predicate_t *pred_table;
  rdsi_table_extent_t preds;
} rdsipath_stream_t;

typedef struct {
    rdsi_table_extent_t elts;
    uint32_t *elt_idxs;  // indices into index->elt_table (RDSI_NO_IDX = tombstone)
} rdsi_matchset_t;

// --- Forward Declarations ---

rdsipath_value_type_t pred_cmp_to_valtype(rdsi_pred_cmp_t cmp);
rdsi_pred_cmp_t str_to_pred_cmp(const char *str, size_t len);
bool is_name_char(char c);

rdsipath_stream_t *rdsipath_stream_init_n(const char *path_str, size_t path_len);
rdsipath_stream_t *rdsipath_stream_init(const char *path_str);
rdsi_return_t rdsipath_parse(rdsipath_stream_t *stream);
void rdsipath_free_stream(rdsipath_stream_t *stream);

rdsi_return_t find_top_level_ors(const char *path, uint32_t *out, uint32_t *n_out);
rdsi_return_t apply_rdsipath(rdsi_index_t *index, const char *path_str,
                             rdsi_matchset_t *ms_out);
rdsi_return_t rdsi_resolve_start_elts(rdsi_index_t *index, const char *rdsipath,
                                      rdsi_matchset_t *matches_out);
rdsi_return_t rdsi_all_elt_paths(rdsi_index_t *index, const char *rdsipath,
                                 uint32_t max_depth, rdsi_string_pool_t *pool_out);


/* =========================================================================
 * 5. Extraction & Inspection Machinery
 * ========================================================================= */

// --- Enums & Structs ---

typedef enum {
  REDIR_FILE_BYTES = 1,
  REDIR_LITERAL = 2,
  BAD_REDIR = -1
} rdsi_redirect_type_t;

typedef struct {
  rdsi_redirect_type_t redir_type;
  uint32_t cache_ref_idx; // 1-based ref_idx to populate in index->ref_cache (0 = none)
  offset offset; // true file offset or literal-pool offset, dep on redir_type
  offset nbytes;
} rdsi_redir_block_t;

typedef struct {
  rdsi_redir_block_t *redir_blocks;
  rdsi_table_extent_t blocks;
} rdsi_redirect_plan_t;

typedef struct {
  rdsi_redirect_plan_t *plan;
  offset cur_offset_in_block;
  size_t curblock_idx;
  rdsi_string_pool_t lit_pool;
  offset file_pos; // the **uncompressed** file position
  rdsi_input_t *stream;
} rdsi_extractor_t;

// --- Forward Declarations ---

// Extraction & slicing
// Returns the uncompressed byte offset of element 0 for a vector SEXP
// (4-byte packed_flags + 4-byte int32 length, or + 12-byte long-vector R_xlen_t).
offset rdsi_vector_payload_start(rdsi_elt_row_t elt_row);
void rdsi_set_seek_table(rdsi_index_t *index, rdsi_input_t *stream);
rdsi_return_t init_extractor(rdsi_index_t *index, rdsi_input_t *stream,
                             uint32_t elt_idx, rdsi_extractor_t *extractor);
rdsi_return_t init_extractor_multi(rdsi_index_t *index, rdsi_input_t *stream,
                                   const uint32_t *elt_idxs, uint32_t n_elts,
                                   rdsi_extractor_t *extractor);
rdsi_return_t init_extractor_str_multi(rdsi_index_t *index, rdsi_input_t *stream,
                                       uint32_t elt_idx, offset str_pos,
                                       offset n_elts,
                                       rdsi_extractor_t *extractor);
rdsi_return_t rdsi_extract_list_data(rdsi_index_t *index, rdsi_input_t *stream,
                                     uint32_t elt_idx, offset idx_in_data,
                                     offset vec_elts_to_read,
                                     rdsi_extractor_t *extractor);
rdsi_return_t rdsi_extract_atomic_data(rdsi_index_t *index, rdsi_input_t *stream,
                                       offset elt_idx, offset idx_in_data,
                                       offset vec_elts_to_read, void *buff,
                                       offset *nbytes_buff);
rdsi_return_t rdsi_read_redir_stream(rdsi_extractor_t *extractor, uint8_t *out,
                                     size_t nbytes, size_t *n_read_out);
rdsi_return_t rdsi_write_subobj_fp(rdsi_extractor_t *extractor, FILE *fp);
rdsi_return_t rdsi_write_subobj_file(rdsi_extractor_t *extractor,
                                     const char *fname);
void free_extractor(rdsi_extractor_t *extractor);

// Inspection & path formatting
int format_elt_label(const rdsi_index_t *index, uint32_t elt_idx,
                     bool path_style, char *buf, size_t buf_cap);
rdsi_return_t rdsi_resolve_elt_path(const rdsi_index_t *index, uint32_t elt_idx,
                                    rdsi_string_pool_t *out);
rdsi_return_t str_lite_index(rdsi_index_t *index, uint32_t elt_idx,
                             uint32_t max_depth, uint32_t max_kids,
                             rdsi_string_pool_t *out);
rdsi_return_t str_lite_rdsipath(rdsi_index_t *index, const char *rdsipath,
                                uint32_t max_depth, uint32_t max_kids,
                                rdsi_string_pool_t *out);


/* =========================================================================
 * 6. Compression & Decompression Codecs
 * ========================================================================= */

// --- Structs ---

#define ZRAN_WINDOW_SIZE      (1024 * 32) // fixed (RFC 1951 32 KiB sliding window)
#define ZRAN_INBUF_SIZE       16384       // tunable
#define BGZF_BLOCK_SIZE       65536u      // fixed (BGZF spec 64 KiB max block)
#define BGZF_MAX_IN_NBYTES    65280u      // fixed (BGZF max payload per 64 KiB block)
#define BZ2_INBUF_SIZE        16384       // tunable
#define XZ_INBUF_SIZE         16384       // tunable
#define XZ_OUTBUF_SIZE        65536       // tunable
#define XZ_WRITER_OUTBUF_SIZE 65536u      // tunable

typedef struct {
    FILE    *fp;
    z_stream strm;
    uint8_t  inbuf[ZRAN_INBUF_SIZE];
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

typedef struct {
    rdsi_seek_header_t hdr; // raw_offset (bytes), comp_offset (bytes)
    uint8_t bits;           // 0..7 intra-byte bit offset
    uint8_t _pad[7];
} rdsi_bz2_point_t;
_Static_assert(sizeof(rdsi_bz2_point_t) == 24, "rdsi_bz2_point_t size mismatch");

typedef struct {
    rdsi_seek_header_t hdr; // raw_offset (bytes), comp_offset (bytes, 4-byte aligned)
    uint8_t check;          // lzma_check (0..15) of enclosing .xz stream
    uint8_t _pad[7];
} rdsi_xz_point_t;
_Static_assert(sizeof(rdsi_xz_point_t) == 24, "rdsi_xz_point_t size mismatch");

#define RDSI_BLOCK_CACHE_SLOTS 4

typedef struct {
    uint8_t *buf;
    offset max_nbytes;
    offset raw_start;
    offset nbytes;
    uint64_t lru_tick;
} rdsi_block_slot_t;

typedef struct rdsi_block_stream {
    FILE *fp;
    uint8_t *outbuf;          // active slot buffer during load_next_block()
    offset max_outbuf_nbytes; // capacity of active slot buffer
    offset block_comp_start;  // byte offset of live block in compressed file
    offset block_raw_start;   // byte offset of live block in uncompressed stream
    offset next_raw_block;    // byte offset of next block in uncompressed stream
    offset next_comp_block;   // byte offset of next block in compressed file
    offset block_nbytes;
    rdsi_seek_table_t *seek_table;
    bool indexing;
    bool has_live_block;

    rdsi_block_slot_t slots[RDSI_BLOCK_CACHE_SLOTS];
    uint64_t cache_tick;
    int cur_slot;

    rdsi_return_t (*load_next_block)(struct rdsi_block_stream *s);
    rdsi_return_t (*skip_block)(struct rdsi_block_stream *s); // NULL => fall back to load_next_block
    rdsi_return_t (*seek_comp_pos)(struct rdsi_block_stream *s, const rdsi_seek_header_t *hdr);
} rdsi_block_stream_t;

typedef struct {
    rdsi_block_stream_t base; // MUST be first
    z_stream strm;
    uint8_t  inbuf[BGZF_BLOCK_SIZE];
} bgzf_stream_t;

typedef struct {
    FILE *fp;
    z_stream zstrm;
    int level;
    bool zstrm_init;
    uint8_t inbuf[BGZF_MAX_IN_NBYTES];
    offset in_nbytes;
    uint8_t outbuf[BGZF_BLOCK_SIZE];
} bgzf_writer_t;

typedef struct {
    rdsi_block_stream_t base; // MUST be first
    uint8_t level;            // 1..9 from BZh<level> header
    uint8_t block_bit_start;  // 0..7 intra-byte bit offset of current block
    uint8_t next_bit_offset;  // 0..7 intra-byte bit offset of next block
    uint8_t *synbuf;          // reusable synthetic 1-block bz2 buffer
    offset  max_synbuf_nbytes;
    uint8_t inbuf[BZ2_INBUF_SIZE];
    offset  in_pos;
    offset  in_nbytes;
} bz2_stream_t;

typedef struct {
    rdsi_block_stream_t base; // MUST be first
    lzma_stream strm;
    lzma_block block;         // must outlive lzma_block_decoder() until LZMA_STREAM_END
    lzma_check check;
    bool in_block;
    bool need_stream_hdr;
    offset fp_offset;         // current FILE * byte position
    lzma_index *file_index;   // lazily parsed .xz index for skip_block
    bool index_probed;
    uint8_t inbuf[XZ_INBUF_SIZE];
    offset in_pos;
    offset in_nbytes;
} xz_stream_t;

typedef struct {
    FILE *fp;
    lzma_stream strm;
    bool strm_init;
    offset block_nbytes;
    offset in_block_nbytes;
    uint8_t outbuf[XZ_WRITER_OUTBUF_SIZE];
} xz_writer_t;

// --- Macros ---

#define STREAM_MODE_IS_BLOCK(mode) ((mode) == bgzf || (mode) == bzip2 || (mode) == xz)
#define ZRAN_SPAN_SIZE (1024 * 1024) // 1 MB
#define XZ_DEFAULT_BLOCK_NBYTES (1024u * 1024u)
#define CHAR_TO_DIGIT(c) ((c) - '0')

// --- Inline Functions ---

static inline int detect_bz2_level(const uint8_t *magic) {
    int digit = (int) CHAR_TO_DIGIT(magic[3]);
    if (strncmp((const char *)magic, "BZh", 3) == 0 &&
        digit > 0 && digit < 10) {
        return digit;
    }
    return -1;
}

static inline bool detect_xz_magic(const uint8_t *magic) {
    static const uint8_t xz_magic[6] = {0xfd, '7', 'z', 'X', 'Z', 0x00};
    return memcmp(magic, xz_magic, sizeof(xz_magic)) == 0;
}

static inline int read_bz2_magic(FILE *fp) {
    uint8_t magic[4] = {0};
    if (fread(magic, 1, sizeof(magic), fp) != sizeof(magic)) return -1;
    return detect_bz2_level(magic);
}

// --- Forward Declarations ---

rdsi_return_t read_zran(void *rdsi_in, void *out, offset n);
rdsi_return_t skip_zran(void *rdsi_in, offset n);
rdsi_return_t seek_zran(void *rdsi_in, offset target);

rdsi_return_t read_block_stream(void *rdsi_in, void *dest, offset nbytes);
rdsi_return_t skip_block_stream(void *rdsi_in, offset n);
rdsi_return_t seek_block_stream(void *rdsi_in, offset n);
rdsi_return_t append_seek_row(rdsi_seek_table_t *st, const void *new_seek_dat, offset nbytes);
offset scan_seek_table_idx(const rdsi_seek_table_t *seek, offset target);
const rdsi_seek_header_t *scan_seek_table(rdsi_seek_table_t *seek, offset target);

void rdsi_block_cache_free(rdsi_block_stream_t *base);
void bgzf_init_block_stream(bgzf_stream_t *bstream, FILE *fp);
rdsi_return_t bgzf_writer_init(bgzf_writer_t *w, FILE *fp, int level);
rdsi_return_t bgzf_writer_write(bgzf_writer_t *w, const void *buf, size_t nbytes);
rdsi_return_t bgzf_writer_finish(bgzf_writer_t *w);
void bgzf_writer_destroy(bgzf_writer_t *w);

void bz2_init_block_stream(bz2_stream_t *bstream, FILE *fp, uint8_t level);

void xz_init_block_stream(xz_stream_t *xstream, FILE *fp);
void xz_free_stream(xz_stream_t *xstream);
rdsi_return_t xz_writer_init(xz_writer_t *w, FILE *fp, uint32_t preset, offset block_nbytes);
rdsi_return_t xz_writer_write(xz_writer_t *w, const void *buf, size_t nbytes);
rdsi_return_t xz_writer_finish(xz_writer_t *w);
void xz_writer_destroy(xz_writer_t *w);

/* Losslessly recompress any RDS/RData file (raw/gz/bgzf/bz2/xz) into BGZF or
 * multi-block XZ. Pass dst_mode == raw for auto (gz->bgzf, xz->xz, else bgzf). */
rdsi_return_t rdsi_recompress_file(const char *src_path, const char *dst_path,
                                   seek_mode_t dst_mode, int level,
                                   offset block_nbytes);

#endif // INDEXRDS_H
