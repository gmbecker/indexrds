#include "indexrds.h"
#include <R.h>
#include <R_ext/Itermacros.h>
#include <R_ext/Rdynload.h>
#include <R_ext/Visibility.h>
#include <Rinternals.h>
#include <math.h>

static void finalize_rdsi_index(SEXP ptr) {
  rdsi_index_t *index = (rdsi_index_t *)R_ExternalPtrAddr(ptr);
  if (index) {
    free_rdsi_index(index);
    R_ClearExternalPtr(ptr);
  }
}

SEXP R_build_rdsi_index(SEXP file, SEXP zran_span) {
  const char *file_path = Rf_translateCharUTF8(STRING_ELT(file, 0));
  rdsi_input_t *stream =
      create_rdsi_stream(file_path, raw, (offset)Rf_asReal(zran_span));
  if (!stream)
    Rf_error("Error opening file for indexing: %s", file_path);
  rdsi_index_t *built = build_rdsi_index(stream);
  free_rdsi_input(stream);
  SEXP ptr = PROTECT(R_MakeExternalPtr(built, R_NilValue, R_NilValue));
  R_RegisterCFinalizerEx(ptr, finalize_rdsi_index, TRUE);
  rdsi_index_t *index = (rdsi_index_t *)R_ExternalPtrAddr(ptr);
  if (!index)
    Rf_error("Undetermined error attempting to build RDSI index");
  if (index->first_error.err_code != RDSI_SUCCESS) {
    Rf_error("Error building RDSI index (code %d): %s",
             (int)index->first_error.err_code,
             index->first_error.msg[0] ? index->first_error.msg
                                       : "unknown error");
  }
  UNPROTECT(1);
  return ptr;
}

SEXP R_read_rdsi_file(SEXP rdsi_filesxp, SEXP target_filesxp) {
  const char *rdsi_path = Rf_translateCharUTF8(STRING_ELT(rdsi_filesxp, 0));
  const char *target_path =
      (target_filesxp != R_NilValue)
          ? Rf_translateCharUTF8(STRING_ELT(target_filesxp, 0))
          : NULL;
  FILE *fp = fopen(rdsi_path, "rb");
  if (!fp)
    Rf_error("Error opening RDSI index file: %s", rdsi_path);

  rdsi_index_t *index = NULL;
  rdsi_return_t rc = read_rdsi_file(fp, target_path, &index);
  fclose(fp);
  if (rc != RDSI_SUCCESS || !index) {
    free_rdsi_index(index);
    Rf_error("Error reading RDSI index file '%s' (%s)", rdsi_path,
             rdsi_strerror(rc));
  }

  SEXP ptr = PROTECT(R_MakeExternalPtr(index, R_NilValue, R_NilValue));
  R_RegisterCFinalizerEx(ptr, finalize_rdsi_index, TRUE);
  UNPROTECT(1);
  return ptr;
}

SEXP R_write_rdsi_file(SEXP ptr, SEXP rdsi_filesxp) {
  rdsi_index_t *index = (rdsi_index_t *)R_ExternalPtrAddr(ptr);
  if (!index)
    Rf_error("Got NULL RDSI index from external ptr");
  const char *rdsi_path = Rf_translateCharUTF8(STRING_ELT(rdsi_filesxp, 0));
  FILE *fp = fopen(rdsi_path, "wb");
  if (!fp)
    Rf_error("Error opening RDSI index file for writing: %s", rdsi_path);
  rdsi_return_t rc = write_rdsi_file(index, fp);
  fclose(fp);
  if (rc != RDSI_SUCCESS)
    Rf_error("Error writing RDSI index file '%s' (%s)", rdsi_path,
             rdsi_strerror(rc));
  return R_NilValue;
}

SEXP R_check_rdsi_freshness(SEXP ptr, SEXP filesxp, SEXP errorsxp) {
  rdsi_index_t *index = (rdsi_index_t *)R_ExternalPtrAddr(ptr);
  if (!index)
    Rf_error("Got NULL RDSI index from external ptr");
  rdsi_return_t rc =
      (filesxp != R_NilValue)
          ? rdsi_check_freshness(
                index, Rf_translateCharUTF8(STRING_ELT(filesxp, 0)))
          : rdsi_index_freshness(index);
  if (rc != RDSI_SUCCESS && Rf_asLogical(errorsxp) == TRUE) {
    Rf_error("RDSI index is stale or invalid (%s)", rdsi_strerror(rc));
  }
  return Rf_ScalarLogical(rc == RDSI_SUCCESS);
}

SEXP R_print_rdsi_index(SEXP ptr, SEXP max_depth, SEXP max_kids,
                        SEXP rdsipathsxp) {
  rdsi_index_t *index = (rdsi_index_t *)R_ExternalPtrAddr(ptr);
  if (!index)
    Rf_error("Got NULL RDSI index from external ptr");

  int md = Rf_asInteger(max_depth);
  int mk = Rf_asInteger(max_kids);
  if (md == NA_INTEGER || md < 0)
    Rf_error("max_depth must be a non-negative integer");
  if (mk == NA_INTEGER || mk < 0)
    Rf_error("max_kids must be a non-negative integer");

  const char *rdsipath =
      (rdsipathsxp != R_NilValue)
          ? Rf_translateCharUTF8(STRING_ELT(rdsipathsxp, 0))
          : NULL;

  rdsi_string_pool_t out_buf = {0};
  rdsi_return_t rc =
      str_lite_rdsipath(index, rdsipath, (uint32_t)md, (uint32_t)mk, &out_buf);
  if (rc != RDSI_SUCCESS) {
    rdsi_pool_free(&out_buf);
    if (rdsipath) {
      Rf_error("Error applying RDSI-Path expression: %s (%s)", rdsipath,
               rdsi_strerror(rc));
    }
    Rf_error("str_lite_index failed (%s)", rdsi_strerror(rc));
  }

  if (out_buf.pool_nbytes > (int64_t)INT_MAX) {
    rdsi_pool_free(&out_buf);
    Rf_error("str_lite_index output exceeds maximum R string length");
  }

  SEXP res = PROTECT(Rf_allocVector(STRSXP, 1));
  SET_STRING_ELT(
      res, 0,
      Rf_mkCharLenCE(out_buf.pool ? (const char *)out_buf.pool : "",
                     (int)out_buf.pool_nbytes, CE_UTF8));
  rdsi_pool_free(&out_buf);
  UNPROTECT(1);
  return res;
}

static void rdsi_inbytes(R_inpstream_t ips, void *buf, int n) {
  if (n <= 0)
    return;
  rdsi_extractor_t *ext = (rdsi_extractor_t *)ips->data;
  size_t got = 0;
  rdsi_return_t rc =
      rdsi_read_redir_stream(ext, (uint8_t *)buf, (size_t)n, &got);
  if (rc != RDSI_SUCCESS || got != (size_t)n) {
    Rf_error("Error reading extracted RDS stream (rc=%d, got=%zu/%d)", (int)rc,
             got, n);
  }
}

static int rdsi_inchar(R_inpstream_t ips) {
  uint8_t c = 0;
  rdsi_inbytes(ips, &c, 1);
  return (int)c;
}

static rdsi_index_t *rdsi_apply_sexp_rpath(SEXP indexsxp, SEXP rdsipathsxp,
                                           rdsi_matchset_t *matches_out) {
  rdsi_index_t *index = (rdsi_index_t *)R_ExternalPtrAddr(indexsxp);
  if (!index)
    Rf_error("Got NULL RDSI index from external ptr");
  const char *rdsipath = Rf_translateCharUTF8(STRING_ELT(rdsipathsxp, 0));

  rdsi_matchset_t matches = {0};
  rdsi_return_t failure = apply_rdsipath(index, rdsipath, &matches);
  if (failure) {
    free(matches.elt_idxs);
    Rf_error("Error applying RDSI-Path expression: %s", rdsipath);
  }
  *matches_out = matches;
  return index;
}

typedef struct {
  uint32_t orig_idx;
  offset start_voffset;
} rdsi_extract_order_t;

typedef struct {
  rdsi_index_t *index;
  rdsi_matchset_t matches;
  rdsi_extract_order_t *order;
  rdsi_input_t *stream;
  rdsi_extractor_t extractor;
  offset start;
  offset n_vec_elts;
  bool succeeded;
} rdsi_extract_ctx_t;

static int cmp_extract_order(const void *a, const void *b) {
  const rdsi_extract_order_t *oa = (const rdsi_extract_order_t *)a;
  const rdsi_extract_order_t *ob = (const rdsi_extract_order_t *)b;
  if (oa->start_voffset < ob->start_voffset) return -1;
  if (oa->start_voffset > ob->start_voffset) return 1;
  return (oa->orig_idx < ob->orig_idx) ? -1 : (oa->orig_idx > ob->orig_idx);
}

static void build_extract_order(rdsi_extract_ctx_t *ctx) {
  uint32_t n = ctx->matches.elts.n_used;
  ctx->order = (rdsi_extract_order_t *)malloc((size_t)n * sizeof(*ctx->order));
  if (!ctx->order) {
    Rf_error("Out of memory allocating extraction order");
  }
  for (uint32_t i = 0; i < n; i++) {
    uint32_t elt_idx = ctx->matches.elt_idxs[i];
    ctx->order[i].orig_idx = i;
    ctx->order[i].start_voffset = ctx->index->elt_table.elt_table[elt_idx].start_voffset;
  }
  if (n > 1) {
    qsort(ctx->order, (size_t)n, sizeof(*ctx->order), cmp_extract_order);
  }
}

static void rdsi_extract_cleanup(void *data) {
  rdsi_extract_ctx_t *ctx = (rdsi_extract_ctx_t *)data;
  free_extractor(&ctx->extractor);
  free(ctx->order);
  ctx->order = NULL;
  free(ctx->matches.elt_idxs);
  ctx->matches.elt_idxs = NULL;
  if (ctx->stream && !ctx->succeeded) {
    rdsi_close_stream(ctx->index);
  }
  ctx->stream = NULL;
}

static SEXP extract_subobjs_body(void *data) {
  rdsi_extract_ctx_t *ctx = (rdsi_extract_ctx_t *)data;
  if (ctx->matches.elts.n_used == 0) {
    return Rf_allocVector(VECSXP, 0);
  }
  build_extract_order(ctx);
  ctx->stream = rdsi_acquire_stream(ctx->index);
  if (!ctx->stream) {
    Rf_error("Error opening file for extraction");
  }

  SEXP ans = PROTECT(Rf_allocVector(VECSXP, ctx->matches.elts.n_used));
  struct R_inpstream_st rinpstream = {0};
  for (uint32_t k = 0; k < ctx->matches.elts.n_used; k++) {
    uint32_t orig_idx = ctx->order[k].orig_idx;
    rdsi_return_t failure = init_extractor(
        ctx->index, ctx->stream, (uint32_t)ctx->matches.elt_idxs[orig_idx],
        &ctx->extractor);
    if (failure) {
      Rf_error("init_extractor failed for match %u (rc=%d)", orig_idx, (int)failure);
    }
    R_InitInPStream(&rinpstream, (R_pstream_data_t)&ctx->extractor,
                    R_pstream_any_format, rdsi_inchar, rdsi_inbytes, NULL,
                    R_NilValue);
    SET_VECTOR_ELT(ans, (R_xlen_t)orig_idx, R_Unserialize(&rinpstream));
  }
  ctx->succeeded = true;
  UNPROTECT(1);
  return ans;
}

SEXP R_rdsi_extract_subobjs(SEXP indexsxp, SEXP rdsipathsxp) {
  rdsi_extract_ctx_t ctx = {0};
  ctx.index = rdsi_apply_sexp_rpath(indexsxp, rdsipathsxp, &ctx.matches);
  return R_ExecWithCleanup(extract_subobjs_body, &ctx, rdsi_extract_cleanup,
                           &ctx);
}

static inline void *rdsi_atomic_dataptr(SEXP vec) {
  if (!RDSI_ATOMIC_EXTRACTABLE(TYPEOF(vec)))
    return NULL;
  void *ret;
  switch (TYPEOF(vec)) {
  case INTSXP:
  case LGLSXP:
    ret = (void *)INTEGER(vec);
    break;
  case REALSXP:
    ret = (void *)REAL(vec);
    break;
  case CPLXSXP:
    ret = (void *)COMPLEX(vec);
    break;
  case RAWSXP:
    ret = (void *)RAW(vec);
    break;
  default:
    return NULL;
  }
  return ret;
}

// slice unserialized ALTREP vectors **without exploding them** 
static SEXP slice_altrep_sexp(SEXP x, offset start, offset n_vec_elts,
                              uint32_t match_idx) {
  int type = TYPEOF(x);
  bool is_atomic = RDSI_ATOMIC_EXTRACTABLE(type);
  bool is_list = (type == VECSXP || type == STRSXP);
  if (!is_atomic && !is_list) {
    Rf_error("rdsi_extract_slice: match %u (ALTREP SEXP type '%s') is not a "
             "supported sliceable vector or list type.",
             match_idx, Rf_type2char(type));
  }

  R_xlen_t xlen = XLENGTH(x);
  offset avail = xlen > 0 ? (offset)xlen : 0;
  if (avail == 0 || start > avail || n_vec_elts > avail - (start - 1) ||
      n_vec_elts > (offset)R_XLEN_T_MAX) {
    Rf_error("Requested slice [start=%llu, n=%llu] out of bounds for match "
             "%u (length %llu)",
             (unsigned long long)start, (unsigned long long)n_vec_elts,
             match_idx, (unsigned long long)avail);
  }

  R_xlen_t start_0 = (R_xlen_t)(start - 1);
  R_xlen_t n = (R_xlen_t)n_vec_elts;
  SEXP out = PROTECT(Rf_allocVector(type, n));

  if (is_atomic) {
#define SLICE_ALTREP_CASE(SEXPTYPE, ETYPE, VTYPE)                              \
  case SEXPTYPE: {                                                             \
    ETYPE *dst = VTYPE(out);                                                   \
    ITERATE_BY_REGION_PARTIAL(                                                 \
        x, px, elt_idx, nb, ETYPE, VTYPE, start_0, n,                          \
        memcpy(dst + (elt_idx - start_0), px, (size_t)nb * sizeof(ETYPE)););   \
    break;                                                                     \
  }
    switch (type) {
      SLICE_ALTREP_CASE(INTSXP, int, INTEGER)
      SLICE_ALTREP_CASE(LGLSXP, int, LOGICAL)
      SLICE_ALTREP_CASE(REALSXP, double, REAL)
      SLICE_ALTREP_CASE(CPLXSXP, Rcomplex, COMPLEX)
      SLICE_ALTREP_CASE(RAWSXP, Rbyte, RAW)
    default:
      break;
    }
#undef SLICE_ALTREP_CASE
  } else if (type == STRSXP) {
    for (R_xlen_t i = 0; i < n; i++) {
      SET_STRING_ELT(out, i, STRING_ELT(x, start_0 + i));
    }
  } else {
    for (R_xlen_t i = 0; i < n; i++) {
      SET_VECTOR_ELT(out, i, VECTOR_ELT(x, start_0 + i));
    }
  }

  UNPROTECT(1);
  return out;
}

static SEXP extract_slice_body(void *data) {
  rdsi_extract_ctx_t *ctx = (rdsi_extract_ctx_t *)data;
  if (ctx->matches.elts.n_used == 0) {
    return Rf_allocVector(VECSXP, 0);
  }

  for (uint32_t i = 0; i < ctx->matches.elts.n_used; i++) {
    offset elt_row_idx = ctx->matches.elt_idxs[i];
    rdsi_elt_row_t elt_row = ctx->index->elt_table.elt_table[elt_row_idx];
    int type = RDS_SXPTYPE(elt_row.packed_flags);
    bool is_atomic = RDSI_ATOMIC_EXTRACTABLE(type);
    bool is_list = (type == VECSXP || type == STRSXP);
    bool is_altrep = (type == ALTREP_SXP);
    uint32_t eltsize = is_atomic ? rdsi_atomic_elt_size(type) : 0;
    if ((!is_atomic && !is_list && !is_altrep) ||
        (is_atomic && eltsize == UINT32_MAX)) {
      Rf_error("rdsi_extract_slice: match %u (SEXP type '%s') is not a "
               "supported sliceable vector or list type.",
               i, rds_type_to_sxpstr((uint32_t)type));
    }
    if (is_altrep) {
      continue;
    }
    offset avail = (type == VECSXP)
                       ? (offset)elt_row.n_kids
                       : (elt_row.length > 0 ? (offset)elt_row.length : 0);
    if (avail == 0 || ctx->start > avail ||
        ctx->n_vec_elts > avail - (ctx->start - 1) ||
        (is_atomic && ctx->n_vec_elts > UINT64_MAX / eltsize) ||
        (type == VECSXP && ctx->n_vec_elts > (offset)INT32_MAX)) {
      Rf_error("Requested slice [start=%llu, n=%llu] out of bounds for match "
               "%u (length %llu)",
               (unsigned long long)ctx->start,
               (unsigned long long)ctx->n_vec_elts, i,
               (unsigned long long)avail);
    }
  }

  build_extract_order(ctx);
  ctx->stream = rdsi_acquire_stream(ctx->index);
  if (!ctx->stream) {
    Rf_error("Error opening file for extraction");
  }

  SEXP ans = PROTECT(Rf_allocVector(VECSXP, ctx->matches.elts.n_used));
  struct R_inpstream_st rinpstream = {0};
  for (uint32_t k = 0; k < ctx->matches.elts.n_used; k++) {
    uint32_t orig_idx = ctx->order[k].orig_idx;
    offset elt_row_idx = ctx->matches.elt_idxs[orig_idx];
    rdsi_elt_row_t elt_row = ctx->index->elt_table.elt_table[elt_row_idx];
    int type = RDS_SXPTYPE(elt_row.packed_flags);

    if (RDSI_ATOMIC_EXTRACTABLE(type)) {
      uint32_t eltsize = rdsi_atomic_elt_size(type);
      offset nbytes = (offset)eltsize * ctx->n_vec_elts;

      SEXP elt = PROTECT(Rf_allocVector(type, (R_xlen_t)ctx->n_vec_elts));
      rdsi_return_t failure = rdsi_extract_atomic_data(
          ctx->index, ctx->stream, elt_row_idx, (offset)(ctx->start - 1),
          ctx->n_vec_elts, rdsi_atomic_dataptr(elt), &nbytes);
      if (failure) {
        Rf_error("rdsi_extract_slice failed for match %u (element index "
                 "%llu, rc=%s)",
                 orig_idx, (unsigned long long)elt_row_idx, rdsi_strerror(failure));
      }
      SET_VECTOR_ELT(ans, (R_xlen_t)orig_idx, elt);
      UNPROTECT(1);
    } else if (type == ALTREP_SXP) {
      rdsi_return_t failure = init_extractor(
          ctx->index, ctx->stream, (uint32_t)elt_row_idx, &ctx->extractor);
      if (failure) {
        Rf_error("rdsi_extract_slice failed for match %u (element index "
                 "%llu, rc=%s)",
                 orig_idx, (unsigned long long)elt_row_idx, rdsi_strerror(failure));
      }
      R_InitInPStream(&rinpstream, (R_pstream_data_t)&ctx->extractor,
                      R_pstream_any_format, rdsi_inchar, rdsi_inbytes, NULL,
                      R_NilValue);
      SEXP full_altrep = PROTECT(R_Unserialize(&rinpstream));
      SEXP sliced =
          slice_altrep_sexp(full_altrep, ctx->start, ctx->n_vec_elts, orig_idx);
      SET_VECTOR_ELT(ans, (R_xlen_t)orig_idx, sliced);
      UNPROTECT(1);
    } else {
      rdsi_return_t failure = rdsi_extract_list_data(
          ctx->index, ctx->stream, (uint32_t)elt_row_idx,
          (offset)(ctx->start - 1), ctx->n_vec_elts, &ctx->extractor);
      if (failure) {
        Rf_error("rdsi_extract_slice failed for match %u (element index "
                 "%llu, rc=%s)",
                 orig_idx, (unsigned long long)elt_row_idx, rdsi_strerror(failure));
      }
      R_InitInPStream(&rinpstream, (R_pstream_data_t)&ctx->extractor,
                      R_pstream_any_format, rdsi_inchar, rdsi_inbytes, NULL,
                      R_NilValue);
      SET_VECTOR_ELT(ans, (R_xlen_t)orig_idx, R_Unserialize(&rinpstream));
    }
  }
  ctx->succeeded = true;
  UNPROTECT(1);
  return ans;
}

SEXP R_rdsi_extract_slice(SEXP indexsxp, SEXP rdsipathsxp, SEXP startsxp,
                          SEXP n_vec_eltsxp) {
  double start_d = Rf_asReal(startsxp);
  double n_vec_elts_d = Rf_asReal(n_vec_eltsxp);

  // recreate the bound checking here to get nice R errors on failure.
  if (!R_FINITE(start_d) || !R_FINITE(n_vec_elts_d) || start_d < 1 ||
      n_vec_elts_d <= 0 || floor(start_d) != start_d ||
      floor(n_vec_elts_d) != n_vec_elts_d) {
    Rf_error("Bad start and n_vec_elts args to rdsi_extract_slice");
    return R_NilValue; // not reached
  }

  rdsi_extract_ctx_t ctx = {0};
  ctx.start = (offset)start_d;
  ctx.n_vec_elts = (offset)n_vec_elts_d;
  ctx.index = rdsi_apply_sexp_rpath(indexsxp, rdsipathsxp, &ctx.matches);
  return R_ExecWithCleanup(extract_slice_body, &ctx, rdsi_extract_cleanup,
                           &ctx);
}

SEXP R_rdsi_all_elt_paths(SEXP indexsxp, SEXP rdsipathsxp, SEXP max_depthsxp) {
  rdsi_index_t *index = (rdsi_index_t *)R_ExternalPtrAddr(indexsxp);
  if (!index)
    Rf_error("Got NULL RDSI index from external ptr");

  const char *rdsipath =
      (rdsipathsxp != R_NilValue)
          ? Rf_translateCharUTF8(STRING_ELT(rdsipathsxp, 0))
          : NULL;

  uint32_t max_depth = UINT32_MAX;
  if (max_depthsxp != R_NilValue) {
    double md = Rf_asReal(max_depthsxp);
    if (!R_FINITE(md) || md < 0 || floor(md) != md || md > (double)UINT32_MAX) {
      Rf_error("max_depth must be a non-negative integer value, or NULL");
    }
    max_depth = (uint32_t)md;
  }

  rdsi_string_pool_t pool = {0};
  rdsi_return_t rc = rdsi_all_elt_paths(index, rdsipath, max_depth, &pool);
  if (rc != RDSI_SUCCESS) {
    rdsi_pool_free(&pool);
    if (rdsipath) {
      Rf_error("Error applying RDSI-Path expression: %s (%s)", rdsipath,
               rdsi_strerror(rc));
    }
    Rf_error("rdsi_all_elt_paths failed (%s)", rdsi_strerror(rc));
  }

  R_xlen_t n_paths = 0;
  for (int64_t pos = 0; pos < pool.pool_nbytes; pos++) {
    if (pool.pool[pos] == '\0')
      n_paths++;
  }

  SEXP ans = PROTECT(Rf_allocVector(STRSXP, n_paths));
  R_xlen_t k = 0;
  int64_t start = 0;
  for (int64_t pos = 0; pos < pool.pool_nbytes; pos++) {
    if (pool.pool[pos] == '\0') {
      SET_STRING_ELT(ans, k,
                     Rf_mkCharLenCE((const char *)(pool.pool + start),
                                    (int)(pos - start), CE_UTF8));
      k++;
      start = pos + 1;
    }
  }

  rdsi_pool_free(&pool);
  UNPROTECT(1);
  return ans;
}

SEXP R_rdsipath_check_parse(SEXP pathsxp) {
  const char *path_str = Rf_translateCharUTF8(STRING_ELT(pathsxp, 0));
  rdsipath_stream_t *s = rdsipath_stream_init(path_str);
  if (!s)
    Rf_error("Error initializing RDSI-Path stream for '%s'", path_str);
  rdsi_return_t rc = rdsipath_parse(s);
  uint64_t curpos = s->curpos;
  uint64_t max_pos = s->max_pos;
  uint32_t n_steps = s->steps.n_used;
  uint32_t n_preds = s->preds.n_used;
  rdsipath_free_stream(s);

  SEXP ans = PROTECT(Rf_allocVector(INTSXP, 2));
  if (rc != RDSI_SUCCESS || curpos != max_pos) {
    INTEGER(ans)[0] = NA_INTEGER;
    INTEGER(ans)[1] = NA_INTEGER;
  } else {
    INTEGER(ans)[0] = (int)n_steps;
    INTEGER(ans)[1] = (int)n_preds;
  }
  SEXP nms = PROTECT(Rf_allocVector(STRSXP, 2));
  SET_STRING_ELT(nms, 0, Rf_mkChar("steps"));
  SET_STRING_ELT(nms, 1, Rf_mkChar("preds"));
  Rf_setAttrib(ans, R_NamesSymbol, nms);
  UNPROTECT(2);
  return ans;
}

typedef struct {
  SEXP object;
  const char *file_path;
  int version;
  int compression;
  FILE *fp;
  bgzf_writer_t *writer;
} rdsi_bgzf_save_ctx_t;

static void rdsi_bgzf_outbytes(R_outpstream_t ops, void *buf, int n) {
  if (n <= 0)
    return;
  bgzf_writer_t *w = (bgzf_writer_t *)ops->data;
  rdsi_return_t rc = bgzf_writer_write(w, buf, (size_t)n);
  if (rc != RDSI_SUCCESS) {
    Rf_error("Error writing BGZF RDS stream (%s)", rdsi_strerror(rc));
  }
}

static void rdsi_bgzf_outchar(R_outpstream_t ops, int c) {
  uint8_t b = (uint8_t)c;
  rdsi_bgzf_outbytes(ops, &b, 1);
}

static void save_bgzf_cleanup(void *data) {
  rdsi_bgzf_save_ctx_t *ctx = (rdsi_bgzf_save_ctx_t *)data;
  if (ctx->writer) {
    bgzf_writer_destroy(ctx->writer);
    free(ctx->writer);
    ctx->writer = NULL;
  }
  if (ctx->fp) {
    fclose(ctx->fp);
    ctx->fp = NULL;
  }
}

static SEXP save_bgzf_body(void *data) {
  rdsi_bgzf_save_ctx_t *ctx = (rdsi_bgzf_save_ctx_t *)data;
  ctx->fp = fopen(ctx->file_path, "wb");
  if (!ctx->fp) {
    Rf_error("Error opening '%s' for BGZF writing", ctx->file_path);
  }
  ctx->writer = (bgzf_writer_t *)calloc(1, sizeof(bgzf_writer_t));
  if (!ctx->writer) {
    Rf_error("Out of memory allocating BGZF writer");
  }
  rdsi_return_t rc = bgzf_writer_init(ctx->writer, ctx->fp, ctx->compression);
  if (rc != RDSI_SUCCESS) {
    Rf_error("Error initializing BGZF writer (%s)", rdsi_strerror(rc));
  }

  struct R_outpstream_st outpstream;
  R_InitOutPStream(&outpstream, (R_pstream_data_t)ctx->writer,
                   R_pstream_xdr_format, ctx->version, rdsi_bgzf_outchar,
                   rdsi_bgzf_outbytes, NULL, R_NilValue);
  R_Serialize(ctx->object, &outpstream);

  rc = bgzf_writer_finish(ctx->writer);
  if (rc != RDSI_SUCCESS) {
    Rf_error("Error finishing BGZF RDS file '%s' (%s)", ctx->file_path,
             rdsi_strerror(rc));
  }
  int close_rc = fclose(ctx->fp);
  ctx->fp = NULL;
  if (close_rc != 0) {
    Rf_error("Error closing BGZF RDS file '%s'", ctx->file_path);
  }
  return R_NilValue;
}

SEXP R_save_rds_bgzf(SEXP object, SEXP filesxp, SEXP versionsxp,
                     SEXP compressionsxp) {
  int version = 0;
  if (versionsxp != R_NilValue) {
    version = Rf_asInteger(versionsxp);
    if (version != 2 && version != 3) {
      Rf_error("version must be NULL, 2, or 3");
    }
  }
  int compression = Rf_asInteger(compressionsxp);
  if (compression == NA_INTEGER || compression < 0 || compression > 9) {
    Rf_error("compression must be an integer between 0 and 9");
  }

  rdsi_bgzf_save_ctx_t ctx = {0};
  ctx.object = object;
  ctx.file_path = Rf_translateCharUTF8(STRING_ELT(filesxp, 0));
  ctx.version = version;
  ctx.compression = compression;
  return R_ExecWithCleanup(save_bgzf_body, &ctx, save_bgzf_cleanup, &ctx);
}

typedef struct {
  SEXP object;
  const char *file_path;
  int version;
  int compression;
  offset block_nbytes;
  FILE *fp;
  xz_writer_t *writer;
} rdsi_xz_save_ctx_t;

static void rdsi_xz_outbytes(R_outpstream_t ops, void *buf, int n) {
  if (n <= 0)
    return;
  xz_writer_t *w = (xz_writer_t *)ops->data;
  rdsi_return_t rc = xz_writer_write(w, buf, (size_t)n);
  if (rc != RDSI_SUCCESS) {
    Rf_error("Error writing block-XZ RDS stream (%s)", rdsi_strerror(rc));
  }
}

static void rdsi_xz_outchar(R_outpstream_t ops, int c) {
  uint8_t b = (uint8_t)c;
  rdsi_xz_outbytes(ops, &b, 1);
}

static void save_blockxz_cleanup(void *data) {
  rdsi_xz_save_ctx_t *ctx = (rdsi_xz_save_ctx_t *)data;
  if (ctx->writer) {
    xz_writer_destroy(ctx->writer);
    free(ctx->writer);
    ctx->writer = NULL;
  }
  if (ctx->fp) {
    fclose(ctx->fp);
    ctx->fp = NULL;
  }
}

static SEXP save_blockxz_body(void *data) {
  rdsi_xz_save_ctx_t *ctx = (rdsi_xz_save_ctx_t *)data;
  ctx->fp = fopen(ctx->file_path, "wb");
  if (!ctx->fp) {
    Rf_error("Error opening '%s' for block-XZ writing", ctx->file_path);
  }
  ctx->writer = (xz_writer_t *)calloc(1, sizeof(xz_writer_t));
  if (!ctx->writer) {
    Rf_error("Out of memory allocating XZ writer");
  }
  rdsi_return_t rc = xz_writer_init(ctx->writer, ctx->fp,
                                    (uint32_t)ctx->compression,
                                    ctx->block_nbytes);
  if (rc != RDSI_SUCCESS) {
    Rf_error("Error initializing XZ writer (%s)", rdsi_strerror(rc));
  }

  struct R_outpstream_st outpstream;
  R_InitOutPStream(&outpstream, (R_pstream_data_t)ctx->writer,
                   R_pstream_xdr_format, ctx->version, rdsi_xz_outchar,
                   rdsi_xz_outbytes, NULL, R_NilValue);
  R_Serialize(ctx->object, &outpstream);

  rc = xz_writer_finish(ctx->writer);
  if (rc != RDSI_SUCCESS) {
    Rf_error("Error finishing block-XZ RDS file '%s' (%s)", ctx->file_path,
             rdsi_strerror(rc));
  }
  int close_rc = fclose(ctx->fp);
  ctx->fp = NULL;
  if (close_rc != 0) {
    Rf_error("Error closing block-XZ RDS file '%s'", ctx->file_path);
  }
  return R_NilValue;
}

SEXP R_save_rds_blockxz(SEXP object, SEXP filesxp, SEXP block_sizesxp,
                        SEXP versionsxp, SEXP compressionsxp) {
  int version = 0;
  if (versionsxp != R_NilValue) {
    version = Rf_asInteger(versionsxp);
    if (version != 2 && version != 3) {
      Rf_error("version must be NULL, 2, or 3");
    }
  }
  int compression = Rf_asInteger(compressionsxp);
  if (compression == NA_INTEGER || compression < 0 || compression > 9) {
    Rf_error("compression must be an integer between 0 and 9");
  }
  double blk_d = Rf_asReal(block_sizesxp);
  if (!R_FINITE(blk_d) || blk_d < 1 || floor(blk_d) != blk_d) {
    Rf_error("block_size must be a single positive integer number of bytes");
  }

  rdsi_xz_save_ctx_t ctx = {0};
  ctx.object = object;
  ctx.file_path = Rf_translateCharUTF8(STRING_ELT(filesxp, 0));
  ctx.version = version;
  ctx.compression = compression;
  ctx.block_nbytes = (offset)blk_d;
  return R_ExecWithCleanup(save_blockxz_body, &ctx, save_blockxz_cleanup, &ctx);
}

SEXP R_rdsi_recompress(SEXP srcsxp, SEXP dstsxp, SEXP modesxp,
                       SEXP block_sizesxp, SEXP compressionsxp) {
  const char *src_path = Rf_translateCharUTF8(STRING_ELT(srcsxp, 0));
  const char *dst_path = Rf_translateCharUTF8(STRING_ELT(dstsxp, 0));
  int mode_i = Rf_asInteger(modesxp);
  seek_mode_t dst_mode;
  if (mode_i == 0) {
    dst_mode = raw; /* auto */
  } else if (mode_i == (int)bgzf) {
    dst_mode = bgzf;
  } else if (mode_i == (int)xz) {
    dst_mode = xz;
  } else {
    Rf_error("Invalid target compression mode %d", mode_i);
  }
  int compression = Rf_asInteger(compressionsxp);
  if (compression == NA_INTEGER || compression < 0 || compression > 9) {
    Rf_error("compression must be an integer between 0 and 9");
  }
  double blk_d = Rf_asReal(block_sizesxp);
  if (!R_FINITE(blk_d) || blk_d < 1 || floor(blk_d) != blk_d) {
    Rf_error("block_size must be a single positive integer number of bytes");
  }

  rdsi_return_t rc = rdsi_recompress_file(src_path, dst_path, dst_mode,
                                          compression, (offset)blk_d);
  if (rc != RDSI_SUCCESS) {
    Rf_error("Error recompressing '%s' to '%s' (%s)", src_path, dst_path,
             rdsi_strerror(rc));
  }
  return R_NilValue;
}

SEXP R_rdsi_close_stream(SEXP indexsxp) {
  rdsi_index_t *index = (rdsi_index_t *)R_ExternalPtrAddr(indexsxp);
  if (index) {
    rdsi_close_stream(index);
  }
  return R_NilValue;
}

SEXP R_make_weak_ref(SEXP key, SEXP val) {
  if (TYPEOF(key) != ENVSXP && TYPEOF(key) != EXTPTRSXP && key != R_NilValue) {
    Rf_error("weak reference key must be an environment, externalptr, or NULL");
  }
  return R_MakeWeakRef(key, val, R_NilValue, FALSE);
}

static const R_CallMethodDef CallEntries[] = {
    {"R_build_rdsi_index", (DL_FUNC)&R_build_rdsi_index, 2},
    {"R_read_rdsi_file", (DL_FUNC)&R_read_rdsi_file, 2},
    {"R_write_rdsi_file", (DL_FUNC)&R_write_rdsi_file, 2},
    {"R_check_rdsi_freshness", (DL_FUNC)&R_check_rdsi_freshness, 3},
    {"R_print_rdsi_index", (DL_FUNC)&R_print_rdsi_index, 4},
    {"R_rdsi_extract_subobjs", (DL_FUNC)&R_rdsi_extract_subobjs, 2},
    {"R_rdsi_extract_slice", (DL_FUNC)&R_rdsi_extract_slice, 4},
    {"R_rdsi_all_elt_paths", (DL_FUNC)&R_rdsi_all_elt_paths, 3},
    {"R_rdsipath_check_parse", (DL_FUNC)&R_rdsipath_check_parse, 1},
    {"R_save_rds_bgzf", (DL_FUNC)&R_save_rds_bgzf, 4},
    {"R_save_rds_blockxz", (DL_FUNC)&R_save_rds_blockxz, 5},
    {"R_rdsi_recompress", (DL_FUNC)&R_rdsi_recompress, 5},
    {"R_rdsi_close_stream", (DL_FUNC)&R_rdsi_close_stream, 1},
    {"R_make_weak_ref", (DL_FUNC)&R_make_weak_ref, 2},
    {NULL, NULL, 0}};

attribute_visible void R_init_indexrds(DllInfo *dll) {
  R_registerRoutines(dll, NULL, CallEntries, NULL, NULL);
  R_useDynamicSymbols(dll, FALSE);
  R_forceSymbols(dll, TRUE);
}
