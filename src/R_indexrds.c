#include "indexrds.h"
#include <R.h>
#include <Rinternals.h>
#include <R_ext/Rdynload.h>
#include <R_ext/Visibility.h>

static void finalize_rdsi_index(SEXP ptr) {
  rdsi_index_t *index = (rdsi_index_t *) R_ExternalPtrAddr(ptr);
  if (index) {
    free_rdsi_index(index);
    R_ClearExternalPtr(ptr);
  }
}

SEXP R_build_rdsi_index(SEXP file, SEXP ser_mode, SEXP zran_span) {
  SEXP ptr;
  double span_d = Rf_asReal(zran_span);
  if (!R_FINITE(span_d) || span_d < 0) Rf_error("zran_span must be a non-negative finite number");
  rdsi_input_t *stream = create_rdsi_stream(
      Rf_translateCharUTF8(STRING_ELT(file, 0)),
      (seek_mode_t) INTEGER_ELT(ser_mode, 0),
      (offset) span_d);
  ptr = PROTECT(R_MakeExternalPtr(build_rdsi_index(stream), R_NilValue, R_NilValue));
  R_RegisterCFinalizerEx(ptr, finalize_rdsi_index, TRUE);
  if (stream) free_rdsi_input(stream);
  rdsi_index_t *index = (rdsi_index_t *) R_ExternalPtrAddr(ptr);
  if (!index) Rf_error("Undetermined error attempting to build RDSI index");
  if (index->first_error.err_code != RDSI_SUCCESS) {
    Rf_error("Error building RDSI index (code %d): %s",
             (int) index->first_error.err_code,
             index->first_error.msg[0] ? index->first_error.msg : "unknown error");
  }
  UNPROTECT(1);
  return ptr;
}

SEXP R_print_rdsi_index(SEXP ptr, SEXP max_depth, SEXP max_kids) {
  rdsi_index_t *index = (rdsi_index_t *) R_ExternalPtrAddr(ptr);
  if (!index) Rf_error("Got NULL RDSI index from external ptr");

  int md = Rf_asInteger(max_depth);
  int mk = Rf_asInteger(max_kids);
  if (md == NA_INTEGER || md < 0) Rf_error("max_depth must be a non-negative integer");
  if (mk == NA_INTEGER || mk < 0) Rf_error("max_kids must be a non-negative integer");

  char *buf = NULL;
  size_t len = 0;

#ifdef _WIN32
  FILE *out = tmpfile();
  if (!out) Rf_error("Failed to create temporary buffer for str_lite_index");
  str_lite_index(index, 0, (uint32_t) md, (uint32_t) mk, out);
  if (fseek(out, 0, SEEK_END) != 0) {
    fclose(out);
    Rf_error("Failed to seek temporary buffer");
  }
  long flen = ftell(out);
  if (flen < 0) {
    fclose(out);
    Rf_error("Failed to get temporary buffer size");
  }
  len = (size_t) flen;
  rewind(out);
  buf = (char *) malloc(len + 1);
  if (!buf) {
    fclose(out);
    Rf_error("Out of memory allocating str_lite_index buffer");
  }
  if (len > 0 && fread(buf, 1, len, out) != len) {
    free(buf);
    fclose(out);
    Rf_error("Failed to read temporary buffer");
  }
  buf[len] = '\0';
  fclose(out);
#else
  FILE *out = open_memstream(&buf, &len);
  if (!out) Rf_error("Failed to open memory stream for str_lite_index");
  str_lite_index(index, 0, (uint32_t) md, (uint32_t) mk, out);
  if (fclose(out) != 0 || !buf) {
    free(buf);
    Rf_error("Failed to finalize memory stream for str_lite_index");
  }
#endif

  if (len > (size_t) INT_MAX) {
    free(buf);
    Rf_error("str_lite_index output exceeds maximum R string length");
  }

  SEXP res = PROTECT(Rf_allocVector(STRSXP, 1));
  SET_STRING_ELT(res, 0, Rf_mkCharLenCE(buf, (int) len, CE_UTF8));
  free(buf);
  UNPROTECT(1);
  return res;
}
static void rdsi_inbytes(R_inpstream_t ips, void *buf, int n) {
    if (n <= 0) return;
    rdsi_extractor_t *ext = (rdsi_extractor_t *) ips->data;
    size_t got = 0;
    rdsi_return_t rc = rdsi_read_redir_stream(ext, (uint8_t *) buf, (size_t) n, &got);
    if (rc != RDSI_SUCCESS || got != (size_t) n) {
        Rf_error("Error reading extracted RDS stream (rc=%d, got=%zu/%d)", (int) rc, got, n);
    }
}

static int rdsi_inchar(R_inpstream_t ips) {
    uint8_t c = 0;
    rdsi_inbytes(ips, &c, 1);
    return (int) c;
}

SEXP R_rdsi_extract_subobjs(SEXP indexsxp, SEXP rdsipathsxp) {
  rdsi_index_t *index = (rdsi_index_t *) R_ExternalPtrAddr(indexsxp);
  SEXP ans;
  rdsi_extractor_t extractor = {0};
  if (!index) Rf_error("Got NULL RDSI index from external ptr");
  const char *fname = index->filename;
  rdsi_input_t *stream = create_rdsi_stream(fname, index->header.seek_mode, 0); 

  if (!stream) Rf_error("Error opening file for indexing");
  const char *rdsipath = Rf_translateCharUTF8(STRING_ELT(rdsipathsxp, 0));

  rdsi_matchset_t matches = {0};
  rdsi_return_t failure = apply_rdsipath(index, rdsipath, &matches);
  if (failure) {
    free(matches.elt_idxs);
    free_rdsi_input(stream);
    Rf_error("Error applying RDSI-Path expression: %s", rdsipath);
    return R_NilValue; //never reached
  }
  if (matches.n_elts == 0) {
    free(matches.elt_idxs);
    free_rdsi_input(stream);
    return Rf_allocVector(VECSXP, 0);
  }
  ans = PROTECT(Rf_allocVector(VECSXP, matches.n_elts));

  struct R_inpstream_st rinpstream = {0};
  

  for (uint32_t i = 0; i < matches.n_elts; i++) {
    failure = init_extractor(index, stream, (uint32_t) matches.elt_idxs[i], &extractor);
    if (failure) {
      free_extractor(&extractor);
      free(matches.elt_idxs);
      free_rdsi_input(stream);
      UNPROTECT(1);
      Rf_error("init_extractor failed for match %u (rc=%d)", i, (int) failure);
    }
     R_InitInPStream(&rinpstream,
                    (R_pstream_data_t) &extractor,
                    R_pstream_any_format,
                    rdsi_inchar,
                    rdsi_inbytes,
                    NULL,
                    R_NilValue);
    SET_VECTOR_ELT(ans, (R_xlen_t) i, R_Unserialize(&rinpstream));
  }
  free_extractor(&extractor);
  free(matches.elt_idxs);
  free_rdsi_input(stream);
  UNPROTECT(1);
  return ans;
}

static const R_CallMethodDef CallEntries[] = {
  {"R_build_rdsi_index",     (DL_FUNC) &R_build_rdsi_index,     3},
  {"R_print_rdsi_index",     (DL_FUNC) &R_print_rdsi_index,     3},
  {"R_rdsi_extract_subobjs", (DL_FUNC) &R_rdsi_extract_subobjs, 2},
  {NULL, NULL, 0}
};

attribute_visible void R_init_indexrds(DllInfo *dll) {
  R_registerRoutines(dll, NULL, CallEntries, NULL, NULL);
  R_useDynamicSymbols(dll, FALSE);
  R_forceSymbols(dll, TRUE);
}
