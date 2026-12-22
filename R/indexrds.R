setClass("indexRDS", slots = list(file = "character", index = "externalptr"))

indexRDS <- function(
  file,
  index_file = NULL,
  zran_span = NA_real_
) {
  if (is(file, "indexRDS")) return(file)
  if (!file.exists(file)) {
    stop("file ", file, "  does not exist.")
  }
  if (length(zran_span) == 1L && is.na(zran_span) && !is.nan(zran_span)) {
    zran_span <- 0
  } else if (length(zran_span) != 1L || !is.numeric(zran_span) || !is.finite(zran_span) || zran_span <= 0) {
    stop("zran_span must be a single positive finite number of bytes, or NA for default.")
  }
  if (!is.null(index_file)) {
    if (!is.character(index_file) || length(index_file) != 1L || is.na(index_file)) {
      stop("index_file must be a single non-NA character path, or NULL.")
    }
    if (file.exists(index_file)) {
      cached <- tryCatch(
        rdsi_load_index(file, index_file, check_freshness = TRUE),
        error = function(e) e
      )
      if (is(cached, "indexRDS")) {
        return(cached)
      }
    }
  }
  ptr <- .Call(R_build_rdsi_index, file, as.numeric(zran_span))
  idx <- new("indexRDS", file = file, index = ptr)
  if (!is.null(index_file)) {
    rdsi_save_index(idx, index_file)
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

rdsi_load_index <- function(file, index_file = NULL, check_freshness = TRUE) {
  if (!is.character(file) || length(file) != 1L || is.na(file)) {
    stop("file must be a single non-NA character path.")
  }
  ## if not giving index_file, check if file ends in .rdsi OR
  ## in .rdata/.rds (case insens). Former case: file,
  ## latter: <file>.rdsi (case preserved)
  if (is.null(index_file)) {
    if (grepl("(\\.rdata|\\.rds)\\.rdsi$", file, ignore.case = TRUE)) {
      index_file <- file
      file <- gsub("\\.rdsi$", "", file, ignore.case = TRUE)
    } else {
      index_file <- paste0(file, ".rdsi")
    }
  } else if (!is.character(index_file) || length(index_file) != 1L || is.na(index_file)) {
    stop("index_file must be a single non-NA character path, or NULL.")
  }
  if (!file.exists(index_file)) {
    stop("RDSI index file ", index_file, " does not exist.")
  }
  ptr <- .Call(R_read_rdsi_file, index_file, file)
  idx <- new("indexRDS", file = file, index = ptr)
  if (isTRUE(check_freshness)) {
    rdsi_check_freshness(idx, error = TRUE)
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
