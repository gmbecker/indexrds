setClass("indexRDS", slots = list(file = "character", index = "externalptr"))

indexRDS <- function(
  file,
  index_file = NULL,
  ser_mode = 0L, # raw
  zran_span = NA_real_
) {
    if (!file.exists(file)) {
        stop("file ", file, "  does not exist.")
    }
    if (length(zran_span) == 1L && is.na(zran_span) && !is.nan(zran_span)) {
        zran_span <- 0
    } else if (length(zran_span) != 1L || !is.numeric(zran_span) || !is.finite(zran_span) || zran_span <= 0) {
        stop("zran_span must be a single positive finite number of bytes, or NA for default.")
    }
    ptr <- .Call(R_build_rdsi_index, file, as.integer(ser_mode), as.numeric(zran_span))
    new("indexRDS", file = file, index = ptr)
}

str_indexRDS <- function(index, max_depth = 4, max_kids = 50) {
    stopifnot(is(index, "indexRDS"))
    str_out <- .Call(R_print_rdsi_index, index@index, as.integer(max_depth), as.integer(max_kids))
    cat(str_out)
    invisible(strsplit(str_out, "\n", fixed = TRUE)[[1]])
}
setMethod("show", "indexRDS",
    definition = function(object) str_indexRDS(object, max_kids = 4)
)
rdsi_extract_objs <- function(index, rdsipath) {
    .Call(R_rdsi_extract_subobjs, index@index, rdsipath)
}
