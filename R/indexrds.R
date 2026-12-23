setClass("indexRDS", slots = list(file = "character", index = "externalptr"))

## last change of serialization version predates inclusion of
## %||% by ~6 years. Keep the convenience, drop the unnecessary
## dependence on R > 4.4.0
if (!exists("%||%", envir = baseenv(), inherits = FALSE)) {
  `%||%` <- function(x, y) if (is.null(x)) y else x
}
##' Generate or Load an RDSI index
##'
##' @param file `(character(1), indexRDS, or NULL)`\cr typically the path to an
##'     `.rds` or `.RData` file, an existing `indexRDS` object, or `NULL` when
##'     `index_file` follows `<file>.rds.rdsi` / `<file>.rdata.rdsi` naming.
##' @param index_file `(character(1) or NULL)`\cr if non-null, the
##'     path to an existing `.rdsi` file.
##' @param index_out `(character(1) or NULL)`\cr if non-null, the
##'     index will be written to this path. Defaults to `index_file`,
##'     meaning if `index_file` is specified but is stale, it will be
##'     replaced by the newly generated index.
##' @param zran_span `(numeric(1))`\cr If newly indexing a non-bgzf
##'     zipped serialization, the span size to use; ignored
##'     otherwise. See Details. Defaults to `NA` which uses the C-level
##'     default of 1MB.
##'
##' @details
##'
##' If `file` is already an `indexRDS` object, a freshness check on the index is
##' performed and if passed, `file` is immediately returned.
##'
##' If `index_file` is specified (and the file exists), the index is loaded with
##' freshness-checking. If the index is viable it is immediately returned.
##'
##' Otherwise, constructs an RDSI index for `file` and returns an
##' `indexRDS` object suitable for interrogating and extracting elements/data
##' from `file`.
##'
##' When `file` is a non-bgzf compressed serialization, `zran_span` is used to
##' tune the index-size vs lookup performance tradeoff of ZRAN indexing (See
##' the performance vignette for more detail). The default of 1MB (when
##' span is `NA_real_`) should be reasonable for general use.
##'
##' @return an `indexRDS` object.
##' @export

indexRDS <- function(
  file = NULL,
  index_file = NULL,
  index_out = index_file,
  zran_span = NA_real_) {
  if (!is.null(index_file) && (!is.character(index_file) || length(index_file) != 1L || is.na(index_file))) {
    stop("Invalid index_file, must be NULL or a single non-NA character path.")
  }
  if (!is.null(index_out) && (!is.character(index_out) || length(index_out) != 1L || is.na(index_out))) {
    stop("Invalid index_out, must be NULL or a single non-NA character path.")
  }
  if (is.null(file) && is.null(index_file)) {
    stop("At least one of file and index_file must be non-NULL.")
  }
  if (length(zran_span) == 1L && is.na(zran_span) && !is.nan(zran_span)) {
    zran_span <- 0
  } else if (length(zran_span) != 1L || !is.numeric(zran_span) || !is.finite(zran_span) || zran_span <= 0) {
    stop("zran_span must be a single positive finite number of bytes, or NA for default.")
  }
  index <- NULL
  if (is(file, "indexRDS")) {
    index <- file
  } else if (!is.null(index_file)) {
    if (file.exists(index_file)) {
      index <- rdsi_load_index(file = file, index_file = index_file, check_freshness = FALSE)
    } else if (is.null(file)) {
      stop("RDSI index file ", index_file, " does not exist.")
    }
  }
  if (!is.null(index)) {
    fresh <- rdsi_check_freshness(index, error = FALSE)
    if (fresh) return(index)
    if (!is(file, "indexRDS") && !is.null(index_file) &&
        (is.null(index_out) || !identical(index_out, index_file))) {
      warning("stale index at ", index_file, " not overwritten due to ",
      "index_out: ", index_out %||% "NULL")
    }
  }
  ## If we didn't early-return, the loaded/supplied index was stale (or absent)
  ## so regenerate from its target file
  if (is(file, "indexRDS")) {
    return(indexRDS(index@file, index_out = index_out, zran_span = if (zran_span == 0) NA_real_ else zran_span))
  }
  if (is.null(file) && !is.null(index) && nzchar(index@file)) {
    file <- index@file
  }
  if (!is.character(file) || length(file) != 1L || is.na(file) || !nzchar(file)) {
    stop("file must be a single non-NA character path, an indexRDS object, or NULL.")
  }
  if (!file.exists(file)) {
    stop("file ", file, " does not exist.")
  }
  ptr <- .Call(R_build_rdsi_index, file, as.numeric(zran_span))
  idx <- new("indexRDS", file = file, index = ptr)
  if (!is.null(index_out)) {
    rdsi_save_index(idx, index_out)
  }
  idx
}

rdsi_check_freshness <- function(index, file = NULL, error = FALSE) {
  stopifnot(is(index, "indexRDS"))
  if (!is.null(file)) {
    if (!is.character(file) || length(file) != 1L || is.na(file)) {
      stop("file must be a single non-NA character path, or NULL.")
    }
  }
  .Call(R_check_rdsi_freshness, index@index, file, isTRUE(error))
}

rdsi_save_index <- function(index, index_file = paste0(index@file, ".rdsi")) {
  stopifnot(is(index, "indexRDS"))
  if (!is.character(index_file) || length(index_file) != 1L || is.na(index_file)) {
    stop("index_file must be a single non-NA character path.")
  }
  .Call(R_write_rdsi_file, index@index, index_file)
  invisible(index_file)
}

rdsi_load_index <- function(file = NULL, index_file = NULL, check_freshness = TRUE, stale_error = TRUE) {
  if (is.null(file) && is.null(index_file)) {
    stop("At least one of file and index_file must be non-NULL.")
  }
  if (!is.null(file) && (!is.character(file) || length(file) != 1L || is.na(file))) {
    stop("file must be a single non-NA character path, or NULL.")
  }
  if (!is.null(index_file) && (!is.character(index_file) || length(index_file) != 1L || is.na(index_file))) {
    stop("index_file must be a single non-NA character path, or NULL.")
  }
  ## Resolve <file> <-> <file>.rdsi default convention when one is omitted
  if (is.null(index_file)) {
    if (grepl("(\\.rdata|\\.rds)\\.rdsi$", file, ignore.case = TRUE)) {
      index_file <- file
      file <- gsub("\\.rdsi$", "", file, ignore.case = TRUE)
    } else {
      index_file <- paste0(file, ".rdsi")
    }
  } else if (is.null(file)) {
    if (grepl("(\\.rdata|\\.rds)\\.rdsi$", index_file, ignore.case = TRUE)) {
      file <- gsub("\\.rdsi$", "", index_file, ignore.case = TRUE)
    } else {
      stop("file must be provided when index_file does not follow <file>.rds.rdsi / <file>.rdata.rdsi naming.")
    }
  }
  if (!file.exists(index_file)) {
    stop("RDSI index file ", index_file, " does not exist.")
  }
  ptr <- .Call(R_read_rdsi_file, index_file, file)
  idx <- new("indexRDS", file = file, index = ptr)
  if (isTRUE(check_freshness)) {
      fresh <- rdsi_check_freshness(idx, error = stale_error)
      if (!fresh) return(NULL)
  }
  idx
}

str_indexRDS <- function(index, max_depth = 4, max_kids = 50, rdsipath = NULL, silent = FALSE) {
  stopifnot(is(index, "indexRDS"))
  if (!is.null(rdsipath)) {
    if (!is.character(rdsipath) || length(rdsipath) != 1L || is.na(rdsipath)) {
      stop("rdsipath must be a single non-NA character string, or NULL.")
    }
  }
  str_out <- .Call(R_print_rdsi_index, index@index, as.integer(max_depth), as.integer(max_kids), rdsipath)
  lines <- strsplit(str_out, "\n", fixed = TRUE)[[1]]
  if (!isTRUE(silent)) {
    cat(str_out)
    invisible(lines)
  } else {
    lines
  }
}
setMethod("show", "indexRDS",
  definition = function(object) str_indexRDS(object, max_kids = 4)
)
rdsi_extract_objs <- function(index, rdsipath) {
  .Call(R_rdsi_extract_subobjs, index@index, rdsipath)
}

rdsi_extract_atomic_data <- function(index, rdsipath, start, n) {
    if (!is.numeric(start) || length(start) != 1L || !is.finite(start) || start < 1) stop("invalid slice start ", start)
    if (!is.numeric(n) || length(n) != 1L || !is.finite(n) || n < 1) stop("invalid slice width ", n)
    if (!is.character(rdsipath) || length(rdsipath) != 1L || is.na(rdsipath)) {
        stop("rdsipath must be a single non-NA character string.")
    }
    if (is.character(index) && length(index) == 1) {
        if (grepl("\\.rdsi$", index, ignore.case = TRUE)) {
            index <- rdsi_load_index(index_file = index)
        } else if (grepl("(\\.rds|\\.rdata)$", index, ignore.case = TRUE)) {
            index <- indexRDS(index)
        }
    }
    if (!is(index, "indexRDS"))
     stop("index must be an indexRDS object ",
        "or a path to a single rdsi, rds, or rdata file.")

    storage.mode(start) <- "double" # force (almost) 64 bit int
    storage.mode(n) <- "double" # force (almost) 64 bit int
    .Call(R_rdsi_extract_atomic_data, index@index, rdsipath, start, n)
}

rdsi_data_row_slice <- function(index, rdsipath, cols = NULL, start, n) {
    index <- indexRDS(index) ## no-op if already an index
    nms <- rdsi_extract_objs(index, paste0(rdsipath), "/@names")
    
    e

  
}
