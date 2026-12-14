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

typedef enum {
    raw = 0,
    zran = 1, // zran-compatible
    bgzf = 2 // bgzf-compatible
} seek_mode;

typedef enum {
    A = 'A',
    X = 'X',
    B = 'B'
} ser_mode;

typedef enum {
    rda = 0,
    rds = 1
} serial_file_type;

typedef enum {
    RDSI_SUCCESS = 0,
    RDSI_READ_ERR = -1,
    RDSI_MEM_ERR = -2,
    RDSI_FORMAT_ERR = -3,
    RDSI_UNSUPPORTED_ERR = -4,
    RDSI_UNKNOWN_ERR = -5
} rdsi_return_t;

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


typedef struct {
    uint8_t magic[5];
    uint32_t index_version;
    seek_mode seek_mode;
    offset seek_table;
    uint64_t target_size; // to detect staleness
    int64_t target_mtime; // to detect staleness
    ser_mode serial_mode; 
    int32_t serial_format_vers;
    int32_t format_write_vers;
    int32_t min_read_vers;
    int32_t encod_str_bytes;
    uint8_t *encod_str; // encoding string length is encod_str_bytes
    serial_file_type serial_type; // RDS/RData
    offset ref_table_offset;
    offset string_pool_offset;
    offset elt_table_offset;
    offset data_start_voffset;
    offset name_table_offset;
} rdsi_header_t;

typedef struct {
    offset str_pool_offset; // UINT64_MAX for nonstring
    offset ref_voffset; //into RDS file, UINT64_MAX for strings
    int64_t str_nbytes; // -1 for nonstring
    uint32_t ref_index;
    uint8_t ref_kind;
} rdsi_ref_row_t;

typedef struct {
    uint32_t n_refs;
    uint32_t max_n_refs; //growable array size
    rdsi_ref_row_t *ref_table;
} rdsi_ref_table_t;

typedef struct {
    offset payload_start_voffset; // start of root obj in RDS
    offset payload_end_voffset;
    offset attrib_start_voffset; // for slicing into the serialized object
    offset attrib_end_voffset;
    offset first_elt_voffset; // UINT64_MAX for no elements.
    int64_t length; //XLENGTH - R_xlen_t is signed int64
    uint32_t packed_flags; // SEXPTYPE and flags for this object
    // all _idx fields use RDSI_NO_IDX as the none/not-applicable flag
    uint32_t first_attr_elt_idx;
    uint32_t n_attrib;
    uint32_t attr_tag_ref_idx;
    uint32_t first_names_idx;
    uint32_t n_kids;
    uint32_t first_elt_idx;
    uint32_t ref_row_idx;
    uint32_t parent_idx;
} rdsi_elt_row_t;

typedef struct {
    uint32_t n_elts; // total rows in elt table incl. 1 for root obj
    uint32_t max_n_elts; //growable array size
    // first in table is self object
    rdsi_elt_row_t *elt_table; // allocated to n_elts
} rdsi_elt_table_t;

typedef struct {
    offset str_offset; // of actual name content
    int64_t str_nbytes;
} rdsi_name_row_t;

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
    seek_mode seek_mode;
    int64_t seek_row_bytes; 
    int64_t n_seek_rows;
    int64_t max_n_seek_rows; //growable array size
    uint8_t *seek_data;
} rdsi_seek_table_t;

typedef struct {
    seek_mode mode;
    serial_file_type file_type;
    ser_mode serial_mode;
    void *stream; // abstraction over file types
    offset (*read)(void *stream, void *buf, uint64_t n); 
    int (*skip)(void *stream, uint64_t n); 
    offset (*position)(void *stream);
    int (*close)(void *stream);
} rdsi_input_t;

typedef struct rdsi_index {
    rdsi_header_t header; 
    rdsi_seek_table_t seek_table;
    rdsi_ref_table_t ref_table;
    rdsi_elt_table_t elt_table;
    rdsi_name_table_t name_table;
    rdsi_string_pool_t string_pool;
    rdsi_error_t first_error; // first_error.err_code == RDSI_SUCCESS (0) means no error
    uint32_t names_ref_idx; // index in ref table for "names" (RDSI_NO_IDX if not seen)
} rdsi_index_t;

int write_rdsi_file(rdsi_index_t *index, FILE *fp); 

rdsi_index_t * build_rdsi_index(rdsi_input_t *stream);

int build_zran_index(const char *gzfile, rdsi_seek_table_t *seek_table);
int build_bgzf_index(const char *bgzffile, rdsi_seek_table_t *seek_table);

uint32_t ref_row_add(rdsi_index_t *rdsi, rdsi_ref_row_t *ref);
rdsi_return_t elt_row_add(rdsi_index_t *rdsi, rdsi_elt_row_t *elt, uint32_t row_idx);
rdsi_return_t name_entry_add(rdsi_index_t *rdsi, offset str_pool_offset, int64_t str_nbytes);
// UINT64_MAX for failure.
rdsi_return_t string_entry_add(rdsi_index_t *rdsi, const uint8_t *str, int32_t nbytes);
rdsi_return_t seek_entry_add(rdsi_index_t *rdsi, const uint8_t *seek_row);

// consume item and maybe add to element table
rdsi_return_t read_item(rdsi_input_t *stream, rdsi_index_t *rdsi, uint32_t row_idx, uint32_t parent_idx, bool skip);
// called from read_item to ensure contiguous array of elts for children of read item.
int64_t reserve_child_elt_rows(rdsi_index_t *rdsi, int64_t n_kids);

rdsi_return_t read_r_xlen_t(rdsi_input_t *stream, rdsi_index_t *rdsi, R_xlen_t *r_xlen_out);

void free_rdsi_index(rdsi_index_t *rdsi);

typedef struct {
    FILE    *fp;
    z_stream strm;
    uint8_t  inbuf[16384]; //tunable
    uint8_t  window[32768]; //from RFC 1951
    uint64_t totin;
    uint64_t totout;
} zran_stream_t;

// rdsipath maybe move to anothr header?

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
  STRING = 32,   // "foo" or 'foo'
  NUMVALUE = 33, // 64bit signed integer 123 (possibly or float in future)
  NO_VALUE = 34, // placeholder for no value (predicates that don't use one)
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
    PRED_LENGTH = 100,
    PRED_TYPE = 101,
    PRED_N_KIDS = 102,
    PRED_N_ATTRIB = 103,
    PRED_NBYTES = 104,
    PRED_IS_OBJ = 105,
    PRED_IS_S4 = 106,
    // new supported index fields to be added here.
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
static inline void *rdsi_grow_array(void *array, uint64_t curused, uint32_t *curmax,
                                    uint64_t n_new, size_t eltsize, uint32_t inflect,
                                    rdsi_return_t *err_out) {
    // if needed is bigger than the structs themselves can handle, error immediately
    if (curused > (uint64_t) UINT32_MAX - 1 || n_new > (uint64_t) UINT32_MAX - 1 - curused) {
        *err_out = RDSI_UNSUPPORTED_ERR;
        return array;
    }
    uint64_t needed = curused + n_new;
    uint64_t newmax = *curmax;

    if (needed <= newmax) {
        *err_out = RDSI_SUCCESS;
        return array;
    }

    if (newmax == 0) newmax = 4;

    while (newmax < needed) {
        newmax += (newmax < inflect ? newmax : newmax / 5 + 1);
    }
    // max we're allowed to allocate, UINT32_MAX is a sentinel
    if (newmax > (uint64_t) UINT32_MAX - 1) {
        newmax = (uint64_t) UINT32_MAX - 1;
    }
    void *new_array = realloc(array, (size_t) (newmax * eltsize));
    if (!new_array) {
        *err_out = RDSI_MEM_ERR;
        return array;
    }
    *curmax = (uint32_t) newmax;
    *err_out = RDSI_SUCCESS;
    return new_array;
}

// grow array if needed to fit req new entries. populates err (RDSI_SUCCESS or
//  RDSI_MEM_ERR or RDSI_UNSUPPORTED_ERR,  if realloc fails or would be too large,
// respectively).
// does NOT return on error
// growth is doubling up to inflect, then adds 20%
// array ptr, current used, current allocation, new count, inflection point, rdsi_return_t err var
// **if reallocation succeeds** array ptr and curmax value are updated as side effects
#define RDSI_MAYBE_GROW(array, curused, curmax, req, inflect, err) \
    ((array) = rdsi_grow_array((array), (curused), &(curmax), (req), sizeof(*(array)), (inflect), &(err)))

rdsi_return_t rdsi_ok_or_fail(offset voffset, rdsi_index_t *index, rdsi_return_t code, const char *msg);

// capture stream position in posvar, then attempt expr.
// (that must return rdsi_return_t). On failure, capture
// the error and its stream position in idx->first_error
//  **if it is currently empty**.
// On error ptr is freed.
#define RDSI_OK_OR_RET_FREE(posvar, strm, idx, expr, msg, ptr) do { \
    (posvar) = (strm)->position(strm); \
    rdsi_return_t _rdsi_err = rdsi_ok_or_fail((posvar), (idx), (expr), (msg)); \
    if (_rdsi_err != RDSI_SUCCESS) { free(ptr); return _rdsi_err; } \
} while (0)

// as above without the free-on-error aspect.
#define RDSI_OK_OR_RET(posvar, strm, idx, expr, msg) \
    RDSI_OK_OR_RET_FREE((posvar), (strm), (idx), (expr), (msg), NULL)

// given ptr and fail (rdsi_return_t var name or value),
// if fail != RDSI_SUCCESS, free ptr and set it to NULL
// then return fail from the calling function.
#define RDSI_ON_ERR_FREE_RET(ptr, fail) do { \
    rdsi_return_t _rdsi_f = (fail); \
    if (_rdsi_f != RDSI_SUCCESS) { free(ptr); (ptr) = NULL; return _rdsi_f; } \
} while (0)

#endif // INDEXRDS_H
