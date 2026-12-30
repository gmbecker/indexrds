#' @keywords internal
#' @useDynLib indexrds, .registration = TRUE
#' @importFrom methods is new setClass setMethod show
"_PACKAGE"

#' RDSI Index Class
#'
#' S4 class representing an in-memory RDSI index pointing to an `.rds` or
#' `.RData` file.
#'
#' @slot file (`character(1)`)\cr Path to the indexed `.rds` or `.RData` file.
#' @slot index (`externalptr`)\cr External pointer to the underlying C
#'     `rdsi_index_t`.
#' @export
setClass("indexRDS", slots = list(file = "character", index = "externalptr"))

## last change of serialization version predates inclusion of
## %||% by ~6 years. Keep the convenience, drop the unnecessary
## dependence on R > 4.4.0
if (!exists("%||%", envir = baseenv(), inherits = FALSE)) {
  `%||%` <- function(x, y) if (is.null(x)) y else x
}
#' Generate or Load an RDSI index
#'
#' @param file (`character(1)`, `indexRDS`, or `NULL`)\cr typically
#'     the path to an `.rds` or `.RData` file, an existing `indexRDS`
#'     object, or `NULL` when `index_file` follows `<file>.rds.rdsi`
#'     / `<file>.rdata.rdsi` naming.
#' @param index_file (`character(1)` or `NULL`)\cr if non-null, the
#'     path to an existing `.rdsi` file.
#' @param index_out (`character(1)` or `NULL`)\cr if non-null, the
#'     index will be written to this path. Defaults to `index_file`,
#'     meaning if `index_file` is specified but is stale, it will be
#'     replaced by the newly generated index.
#' @param zran_span (`numeric(1)`)\cr If newly indexing a non-bgzf
#'     zipped serialization, the span size to use; ignored
#'     otherwise. See Details. Defaults to `NA` which uses the
#'     C-level default of 1MB.
#'
#' @details
#'
#' If `file` is already an `indexRDS` object, a freshness check on
#' the index is performed and if passed, `file` is immediately
#' returned.
#'
#' If `index_file` is specified (and the file exists), the index is
#' loaded with freshness-checking. If the index is viable it is
#' immediately returned.
#'
#' Otherwise, constructs an RDSI index for `file` and returns an
#' `indexRDS` object suitable for interrogating and extracting
#' elements/data from `file`.
#'
#' When `file` is a non-bgzf compressed serialization, `zran_span` is
#' used to tune the index-size vs lookup performance tradeoff of ZRAN
#' indexing (See the performance vignette for more detail). The
#' default of 1MB (when span is `NA_real_`) should be reasonable for
#' general use.
#'
#' @return an `indexRDS` object.
#' @export
indexRDS <- function(
  file = NULL,
  index_file = NULL,
  index_out = index_file,
  zran_span = NA_real_
) {
  if (
    !is.null(index_file) &&
      (!is.character(index_file) ||
        length(index_file) != 1L ||
        is.na(index_file))
  ) {
    stop("Invalid index_file, must be NULL or a single non-NA character path.")
  }
  if (
    !is.null(index_out) &&
      (!is.character(index_out) || length(index_out) != 1L || is.na(index_out))
  ) {
    stop("Invalid index_out, must be NULL or a single non-NA character path.")
  }
  if (is.null(file) && is.null(index_file)) {
    stop("At least one of file and index_file must be non-NULL.")
  }
  if (length(zran_span) == 1L && is.na(zran_span) && !is.nan(zran_span)) {
    zran_span <- 0
  } else if (
    length(zran_span) != 1L ||
      !is.numeric(zran_span) ||
      !is.finite(zran_span) ||
      zran_span <= 0
  ) {
    stop(
      "zran_span must be a single positive finite number of bytes, or NA for default."
    )
  }
  index <- NULL
  if (is(file, "indexRDS")) {
    index <- file
  } else if (!is.null(index_file)) {
    if (file.exists(index_file)) {
      index <- rdsi_load_index(
        file = file,
        index_file = index_file,
        check_freshness = FALSE
      )
    } else if (is.null(file)) {
      stop("RDSI index file ", index_file, " does not exist.")
    }
  }
  if (!is.null(index)) {
    fresh <- rdsi_check_freshness(index, error = FALSE)
    if (fresh) {
      return(index)
    }
    if (
      !is(file, "indexRDS") &&
        !is.null(index_file) &&
        (is.null(index_out) || !identical(index_out, index_file))
    ) {
      warning(
        "stale index at ",
        index_file,
        " not overwritten due to ",
        "index_out: ",
        index_out %||% "NULL"
      )
    }
  }
  ## If we didn't early-return, the loaded/supplied index was stale (or absent)
  ## so regenerate from its target file
  if (is(file, "indexRDS")) {
    return(
      indexRDS(
        index@file,
        index_out = index_out,
        zran_span = if (zran_span == 0) NA_real_ else zran_span
      )
    )
  }
  if (is.null(file) && !is.null(index) && nzchar(index@file)) {
    file <- index@file
  }
  if (
    !is.character(file) || length(file) != 1L || is.na(file) || !nzchar(file)
  ) {
    stop(
      "file must be a single non-NA character path, an indexRDS object, or NULL."
    )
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

#' Check RDSI Index Freshness
#'
#' @param index (`indexRDS`)\cr An (already loaded) rdsi index.
#' @param file (`character(1)` or `NULL`)\cr Path to the target `rds`/`RData`
#'     serialization, or `NULL` (the default) to check against `index@file`.
#' @param error (`logical(1)`)\cr Should staleness of `index` result
#'     in an error? Defaults to `FALSE`
#'
#' @details To check freshness of an index file on disk, it
#' must first be loaded, use [rdsi_load_index()] (which defaults
#' to `check_freshness = TRUE` and `stale_error = TRUE`).
#'
#' @returns `TRUE`/`FALSE` (or possibly throws an error if
#'     `error=TRUE`).
#' @export
rdsi_check_freshness <- function(index, file = NULL, error = FALSE) {
  stopifnot(is(index, "indexRDS"))
  if (!is.null(file)) {
    if (!is.character(file) || length(file) != 1L || is.na(file)) {
      stop("file must be a single non-NA character path, or NULL.")
    }
  }
  .Call(R_check_rdsi_freshness, index@index, file, isTRUE(error))
}

#' Write RDSI Index To Disk
#'
#' @param index (`indexRDS`)\cr An (already loaded) rdsi index.
#' @param index_file (`character(1)`)\cr Path to write the index
#'     to. Defaults to `<rds/Rdata name>.rdsi`.
#'
#' @returns `index_file`, invisibly.
#' @export
rdsi_save_index <- function(index, index_file = paste0(index@file, ".rdsi")) {
  stopifnot(is(index, "indexRDS"))
  if (
    !is.character(index_file) || length(index_file) != 1L || is.na(index_file)
  ) {
    stop("index_file must be a single non-NA character path.")
  }
  .Call(R_write_rdsi_file, index@index, index_file)
  invisible(index_file)
}

#' Load an RDSI Index From Disk
#'
#' @param file (`character(1)` or `NULL`)\cr The target *RDS/RData*
#'     file, or `NULL`.
#' @param index_file (`character(1)` or `NULL`)\cr The *RDSI index
#'     file* to directly load from. Defaults to `file` appended with
#'     `.rdsi` when `file` is non-`NULL`.
#' @param check_freshness (`logical(1)`)\cr Should freshness of the
#'     index be checked after load. Defaults to `TRUE`.
#' @param stale_error (`logical(1)`)\cr If `check_freshness`, should
#'     an error be thrown upon stale index. Defaults to `TRUE`.
#'
#' @returns an `indexRDS` index object, or `NULL` if `check_freshness = TRUE`,
#'     `stale_error = FALSE`, and the index is stale.
#' @export
rdsi_load_index <- function(
  file = NULL,
  index_file = NULL,
  check_freshness = TRUE,
  stale_error = TRUE
) {
  if (is.null(file) && is.null(index_file)) {
    stop("At least one of file and index_file must be non-NULL.")
  }
  if (
    !is.null(file) && (!is.character(file) || length(file) != 1L || is.na(file))
  ) {
    stop("file must be a single non-NA character path, or NULL.")
  }
  if (
    !is.null(index_file) &&
      (!is.character(index_file) ||
        length(index_file) != 1L ||
        is.na(index_file))
  ) {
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
      stop(
        "file must be provided when index_file does not follow <file>.rds.rdsi / <file>.rdata.rdsi naming."
      )
    }
  }
  if (!file.exists(index_file)) {
    stop("RDSI index file ", index_file, " does not exist.")
  }
  ptr <- .Call(R_read_rdsi_file, index_file, file)
  idx <- new("indexRDS", file = file, index = ptr)
  if (isTRUE(check_freshness)) {
    fresh <- rdsi_check_freshness(idx, error = stale_error)
    if (!fresh) {
      return(NULL)
    }
  }
  idx
}

#' Inspect `RDS`/`RData` File Contents Without Deserialization
#'
#' Prints and returns a `str`-style structural summary of an `.rds` or `.RData`
#' serialization (or a previously built [indexRDS()] object) without
#' deserializing payloads.
#'
#' @param file (`indexRDS` or `character(1)`)\cr A loaded `indexRDS` object, or
#'     a path to an `.rds`, `.RData`, or `.rdsi` file.
#' @param max_depth (`numeric(1)`)\cr Maximum parent->child depth to
#'     traverse for the summary. Defaults to `4`, `0` indicates no
#'     maximum.
#' @param max_kids (`numeric(1)`)\cr The maximum number of child
#'     elements *to display* per object, which will be distributed
#'     evenly before and after a truncated middle section, if
#'     necessary. Defaults to `50`, `0` indicates no maximum.
#' @param rdsipath (`character(1)` or `NULL`)\cr An RDSIPath expression
#'     resolving to the subobject(s) to summarize, or `NULL` (the
#'     default) to summarize the full serialization.
#' @param silent (`logical(1)`)\cr When `TRUE`, the summary is not
#'     rendered to screen, only returned. Defaults to `FALSE`
#'
#' @returns A character vector containing the individual lines of
#'     text making up the summary. By default also displays the
#'     summary in the terminal as a side-effect.
#' @seealso `vignette("rdsipath", package = "indexrds")` for illustrative
#'     `RDSIPath` expressions and common pitfalls; [rdsi_extract_objs()] for
#'     the `RDSIPath` syntax specification.
#' @export
inspectRDS <- function(file, max_depth = 4, max_kids = 50, rdsipath = NULL, silent = FALSE) {
  if (is(file, "indexRDS")) {
    index <- file
  } else {
    index <- indexRDS(file)
  }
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
#' @rdname inspectRDS
#' @param object (`indexRDS`)\cr An `indexRDS` object to display.
#' @export
setMethod("show", "indexRDS", definition = function(object) {
  inspectRDS(object, max_kids = 4)
})

#' @rdname inspectRDS
#' @param ... Additional arguments passed to [inspectRDS()].
#' @exportS3Method utils::str indexRDS
str.indexRDS <- function(object, ...) {
  inspectRDS(object, ...)
}

#' Extract Subobject(s) From An R Serialization
#'
#' @param index (`indexRDS` or `character(1)`)\cr A loaded RDSI index, or a path
#'     to an existing `.rds` or `.RData` serialization on disk.
#' @param rdsipath (`character(1)`)\cr An RDSIPath expression for the
#'     object(s) to extract. See the RDSIPath Syntax section.
#'
#' @section RDSIPath Syntax:
#'
#' `RDSIPath` is a subset of `XPath` for addressing locations within
#' indexed R serializations (`.rds`/`Rdata` files). It supports the
#' following `XPath` elements (with caveats that are discussed
#' below):
#'
#' - `/` - `CHILD` axis, translates to "directly under/within", i.e., `/a/b`
#'   resolves to all elements named `b` which are direct children of
#'   (sub)elements themselves named `a`.
#' - `//` - `DESCENDANT` axis, translates to "anywhere underneath/within", so
#'   `/a//b` translates to all elements named `b` found *anywhere within the
#'   structure of an element named `a`*.
#' - `.` - `HERE` step, re-selects all incoming matches.
#' - `..` - `PARENT` step, selects the direct parent of each incoming match.
#'   This can be chained to walk back up the nesting structure.
#' - `*` - `WILDCARD` step, matches any name.
#' - `<name>` - `NAME` step, matches named elements according to the axis it
#'   follows, see above.
#' - `(name1|name2)`, `(name1|name2|...)` - `ORSTEP` step, matches all children
#'   (under `/`) or descendants (under `//`) of the incoming position with names
#'   exactly matching any of the individual listed names.
#' - `@attr` - `ATTRIBUTE` step, matches the R attribute `attr`.
#' - `@@@@field` - `FIELD` indexed-metadata accessor, matches the *metadata field captured within the rdsi
#'   index* `field`. Can only be used within predicates.
#' - `[i]` - `POSITION` predicate, restricts its step to the `i`th element of
#'   its match set. Matches nothing if fewer than `i` matches would have
#'   occurred at this step if it were removed.
#' - `[name]` - `CHILD EXISTENCE` predicate, restricts matches to those who have
#'   a direct named child `name`.
#' - `[@attr]` - `ATTRIBUTE EXISTENCE` predicate, restricts matches to those
#'   that have an `attr` attribute. Cannot be used on either side of a
#'   comparison or (non)equality predicate.
#' - `[@@@@field = ]`, `[@@@@field != ]` - `EQUALITY/NONEQUALITY` predicates,
#'   equality and non-equality predicates. See details below.
#' - `[@@@@field < ]`, `[@@@@field <= ]`, `[@@@@field > ]`, `[@@@@field >= ]` -
#'   `COMPARISON` predicates, restrict matches to those with *index metadata
#'   field values* meeting the criteria.
#' - `[__ or __]`, `[__ and __]` - `COMPOUND` predicates.  Evaluated giving
#'   `and` higher precedence than `or`.
#' - \verb{[ ][ ]} - `CHAINED` predicate list (meta-structure). Multiple predicates which are applied
#'   independently in sequence (the second predicate operating on the match
#'   set generated by applying the first, and so on).
#'
#' Index metadata fields available for `@@@@` referencing:
#'
#' - `length` - R vector/container length (`XLENGTH`).
#' - `type` - R `SEXPTYPE` name (e.g., `"INTSXP"`, `"REALSXP"`, `"VECSXP"`,
#'   `"S4SXP"`).
#' - `n_kids` - number of indexed child elements.
#' - `n_attrib` - number of indexed attributes.
#' - `nbytes` - serialized payload size in bytes.
#' - `is_obj` - `1` if the R object bit is set, `0` otherwise.
#' - `is_s4` - `1` if the R S4 object bit is set, `0` otherwise.
#' - `class` - the *class vector* of the object, interned during indexing.
#'
#' Attributes *can only be used for existence or retrieval*, the
#' `RDSIPath` engine does not itself access any part of the indexed
#' `RDS/RData` file. Only attributes which are interned at indexing
#' time (currently only `class`) are available for use in comparison
#' predicates, and those should be addressed via `@@@@`.
#'
#' Index fields, on the other hand, cannot be used in `NAME` steps, as they
#' do not represent data locations within the serialized file, so
#' \verb{/*[@@@@length=1]} is valid `RDSIPath`, but `/a/@@@@length` is not.
#'
#' The `class` metadata field acts somewhat differently for `=` and
#' particularly `!=` than one might expect coming from `XPath`:
#' \verb{[@@@@class="data.frame"]} translates to ***any element of the class
#' vector is equal to `"data.frame"`***, roughly translating to S3
#' inheritance with the caveat that implicit classes are not
#' captured. \verb{[@@@@class!="data.frame"]} on the other hand, translates
#' to ***there are no elements of the class vector equal to
#' `"data.frame"`***, deviating significantly from its meaning in
#' `XPath` and being roughly analogous to `!inherits` with the same
#' caveat as `=`.  `==` is provided as an ergonomic alias for `=`
#' within predicates for R users' convenience.
#'
#' Union Expressions:
#'
#' RDSIPath supports `XPath`'s union expression (`'path1|path2'`)
#' meta-structure, provided that each individual path is valid RDSIPath.
#'
#' For *all* `RDSIPath` expressions, each unique matching
#' (sub)element is returned exactly once. When there are multiple
#' ways to arrive at some elements, e.g., the path is a union expression
#' and/or contains multiple `DESCENDANT` axis steps, the unique
#' matched elements are returned in breadth-first search order within
#' each union branch, in union branch order.
#'
#' @section RDSIPath Known Caveats and Limitations And Their Workarounds:
#' 
#' - Positional predicates (e.g., `[2]`) filter *the match set*; they do not
#'   descend into a match's children as `[1]` would in R.
#'   - Workaround: `/a/*[2]` will match the second element of `a`, `/a/*[2 and
#'     @@@@class = 'data.frame']` will match the second element of (all) top-level
#'     objects named `a` *if and only if* that second element is a `data.frame`,
#'     otherwise it will match nothing.
#' - The elements of atomic vectors are not addressable as children; `/intvec/*`
#'   will match nothing.
#'   - Workaround: use [rdsi_extract_slice()] to extract a subset of values
#'     from a serialized atomic vector
#' - The `RDSI` index does *not* treat length-one objects as children of
#'   themselves the way R does (i.e., `list(5)[1][1][1][1]` in R is `list(5)`).
#'   `/list5/*[1]` will match the numeric vector `5`, while `/list5/*[1]/*[1]`
#'   will match nothing.
#' - The *values* of attributes not interned into the index (currently only
#'   `class` is) cannot be used in comparison predicates, only existence ones.
#' - `RDSI` indexing does not support `ASCII` serializations.
#' - Files with over `UINT32_MAX` (~4.29e9) *indexed objects* are not supported.
#'   Note that this does not affect the ability to index serializations
#'   containing a small number of long atomic vectors, for the same reason that
#'   you cannot path to their individual elements, as described above. The
#'   degenerate case of serializing `as.list()` on a long vector, however,
#'   cannot be indexed.
#' - Pathing by name is not supported in the rare case that a name contains both
#'   `'` and `"` simultaneously. Positional indexing (`/parent/[15]`) is
#'   supported in these cases.
#'   - Workaround: ... Stop it. Get some help.
#'
#' @returns A list of zero or more subobjects matched by `rdsipath`,
#'     extracted from the indexed serialization back into their
#'     original form (up to the fidelity of R's own deserialization).
#' @seealso `vignette("rdsipath", package = "indexrds")` for illustrative
#'     `RDSIPath` expressions and common pitfalls.
#' @export
rdsi_extract_objs <- function(index, rdsipath = NULL) {
  if (
    is.null(rdsipath) ||
      !is.character(rdsipath) ||
      length(rdsipath) != 1 ||
      is.na(rdsipath)
  ) {
    stop("rdsipath must be a single non-NA string.")
  }
  index <- indexRDS(index)
  .Call(R_rdsi_extract_subobjs, index@index, rdsipath)
}

#' Extract Contiguous Slice(s) From Vector(s) or List(s)
#'
#' Reads a contiguous slice `[start, start + n - 1]` directly from
#' one or more fixed-width atomic vectors (`INTSXP`, `LGLSXP`,
#' `REALSXP`, `CPLXSXP`, or `RAWSXP`), character vectors (`STRSXP`),
#' or lists (`VECSXP`) matched by `rdsipath` without deserializing the
#' full vector, list, or file.
#'
#' @param index (`indexRDS` or `character(1)`)\cr A loaded `indexRDS`
#'     object, or a path to an `.rdsi`, `.rds`, or `.RData` file.
#' @param rdsipath (`character(1)`)\cr An `RDSIPath` expression
#'     matching one or more sliceable vectors or lists. See Details.
#' @param start (`numeric(1)`)\cr 1-based starting element index (`>=
#'     1`).
#' @param n (`numeric(1)`)\cr Number of contiguous elements to read
#'     (`>= 1`).
#'
#' @details
#' Performance characteristics vary by `SEXPTYPE`:
#' - **Fixed-width atomics (`INTSXP`, `LGLSXP`, `REALSXP`, `CPLXSXP`,
#'   `RAWSXP`):** `O(1)` seek directly to element `start` followed by a raw
#'   byte read and endian decode (no R unserialization).
#' - **Lists (`VECSXP`):** `O(1)` seek to child `start` via the index, then
#'   unserializes only the `n` requested elements (preserving shared `REFSXP`
#'   references across elements in the slice).
#' - **Character vectors (`STRSXP`):** `O(start)` sequential header-skip scan
#'   over the preceding `start - 1` `CHARSXP` headers (without interning them
#'   into R's global string cache), then unserializes only the `n` requested
#'   strings (preserving encodings and `NA_character_`).
#'
#' @returns A list of extracted slices, one per matched element (empty list
#'     if `rdsipath` matches nothing).
#'
#' @note Attributes (including `names`, `class`, `levels`, and `dim`) are not
#'     carried over from the original container object.
#' @seealso `vignette("rdsipath", package = "indexrds")` for illustrative
#'     `RDSIPath` expressions and common pitfalls; [rdsi_extract_objs()] for
#'     the `RDSIPath` syntax specification.
#' @importFrom stats setNames
#' @export
rdsi_extract_slice <- function(index, rdsipath, start, n, keep_attrs = c("auto", "all", "none")) {
  keep_attrs <- match.arg(keep_attrs)
  if (!is.numeric(start) || length(start) != 1L || !is.finite(start) || start < 1) {
    stop("invalid slice start ", start)
  }
  if (!is.numeric(n) || length(n) != 1L || !is.finite(n) || n < 1) {
    stop("invalid slice width ", n)
  }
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
  if (!is(index, "indexRDS")) {
    stop(
      "index must be an indexRDS object ",
      "or a path to a single rdsi, rds, or rdata file."
    )
  }

  storage.mode(start) <- "double" # force (almost) 64 bit int
  storage.mode(n) <- "double" # force (almost) 64 bit int
  norm_paths <- rdsi_normalize_path(rdsipath, index)
  if (length(norm_paths) == 0L) return(list())

  is_plt <- vapply(norm_paths, .is_posixlt_path, logical(1), index = index)
  if (!any(is_plt)) {
    ## ret here is the *list* of 1 or more extracted slices with no attributes
    ret <- .Call(R_rdsi_extract_slice, index@index, rdsipath, start, n)
    if (keep_attrs == "none") return(ret)
    return(.handle_slice_attrs_batch(
      ret, index = index, norm_paths = norm_paths,
      keep_attrs = keep_attrs, start = start, n = n
    ))
  }

  mapply(
    function(p, plt_flag) {
      if (plt_flag) {
        return(.slice_posixlt(index, p, start, n, keep_attrs))
      }
      val <- .Call(R_rdsi_extract_slice, index@index, p, start, n)[[1L]]
      if (keep_attrs == "none") return(val)
      .handle_slice_attrs(
        val, index = index, rdsipath = p,
        keep_attrs = keep_attrs, start = start, n = n
      )
    },
    norm_paths,
    is_plt,
    SIMPLIFY = FALSE,
    USE.NAMES = FALSE
  )
}

path_to_sub_path <- function(rdsipath, names = "*", is_attr = FALSE) {
  if (rdsipath == "/") rdsipath <- ""
  prefix <- ""
  if (isTRUE(is_attr)) prefix <- "@"
  if (identical(names, "*")) return(paste0(rdsipath, "/", prefix, "*"))
  qchar <- ifelse(grepl("'", names, fixed = TRUE), '"', "'")
  toks <- paste0(prefix, qchar, names, qchar)
  paste0(rdsipath, "/(", paste(toks, collapse = "|"), ")")
}

.slice_eltwise_attr <- function(index, rdsipath, start, n, attr_name = "names") {
  stopifnot(
    length(rdsipath) == 1 && !is.na(rdsipath)
  )
  storage.mode(start) <- "double"
  storage.mode(n) <- "double"
  rdsipath <- path_to_sub_path(rdsipath, attr_name, is_attr = TRUE)
  if (!rdsi_path_exists(rdsipath, index)) return(NULL)
  .Call(R_rdsi_extract_slice, index@index, rdsipath, start, n)[[1L]]
}

.slice_df_rownames <- function(index, rdsipath, start, n) {
  stopifnot(length(rdsipath) == 1L && !is.na(rdsipath))
  rn_path <- path_to_sub_path(rdsipath, "row.names", is_attr = TRUE)
  if (!rdsi_path_exists(rn_path, index)) {
    return(seq.int(start, length.out = n))
  }

  ## Compact representations (ALTREP_SXP or length-2 INTSXP c(NA_integer_, ±N))
  ## are tiny on disk and cannot be sliced via R_rdsi_extract_slice directly.
  is_compact_candidate <-
    rdsi_path_exists(paste0(rn_path, "[@@type = 'ALTREP_SXP']"), index) ||
    rdsi_path_exists(paste0(rn_path, "[@@type = 'INTSXP' and @@length = 2]"), index)
  if (!is_compact_candidate) {
    return(.slice_eltwise_attr(index, rdsipath, start, n, "row.names"))
  }

  rn <- rdsi_extract_objs(index, rn_path)[[1L]]
  end_row <- start + n - 1
  if (is.integer(rn) && length(rn) == 2L && is.na(rn[1L])) {
    total_n <- abs(rn[2L])
    if (end_row > total_n) {
      stop("slice [", start, ", ", end_row, "] exceeds data.frame nrows ", total_n)
    }
    return(seq.int(start, length.out = n))
  }
  if (end_row > length(rn)) {
    stop("slice [", start, ", ", end_row, "] exceeds row.names length ", length(rn))
  }
  rn[seq.int(start, length.out = n)]
}

.get_attr_names <- function(index, rdsipath) {
  norm_parent <- rdsi_normalize_path(rdsipath, index)
  if (length(norm_parent) != 1L) return(character(0))
  prefix <- paste0(norm_parent, "/@")
  if (norm_parent == "/") prefix <- "/@"
  attrpaths <- rdsi_normalize_path(path_to_sub_path(norm_parent, "*", is_attr = TRUE), index)
  attrnms <- substr(attrpaths, nchar(prefix) + 1L, nchar(attrpaths))
  sub("^(['\"])(.*)\\1$", "\\2", attrnms)
}
.is_posixlt_path <- function(index, p) {
  if (p == "/") {
    return(
      rdsi_path_exists("/@class", index) &&
        "POSIXlt" %in% rdsi_extract_objs(index, "/@class")[[1L]]
    )
  }
  rdsi_path_exists(paste0(p, "[@@class = 'POSIXlt']"), index)
}

.slice_posixlt <- function(index, rdsipath, start, n, keep_attrs) {
  field_path <- path_to_sub_path(rdsipath, "*", is_attr = FALSE)
  fields <- rdsi_extract_slice(
    index, field_path, start = start, n = n, keep_attrs = keep_attrs
  )
  if (keep_attrs == "none") return(fields)
  attrnms <- .get_attr_names(index, rdsipath)
  if (keep_attrs == "auto") {
    attrnms <- intersect(attrnms, .auto_attr_names)
  }
  if (length(attrnms) > 0L) {
    atvals <- rdsi_extract_objs(
      index, path_to_sub_path(rdsipath, attrnms, is_attr = TRUE)
    )
    stopifnot(length(atvals) == length(attrnms))
    names(atvals) <- attrnms
    attributes(fields) <- atvals
  }
  fields
}

.auto_attr_names <- c("names", "class", "levels", "label", "tzone", "balanced")
.eltwise_attr_names <- c("names", "row.names")
.handle_slice_attrs_batch <- function(ret, index, norm_paths, keep_attrs, start, n) {
  k <- length(norm_paths)
  other_nms_list <- vector("list", k)
  other_paths_list <- vector("list", k)
  name_paths <- character(0)
  name_elt_idxs <- integer(0)

  for (i in seq_len(k)) {
    p <- norm_paths[i]
    attrnms <- .get_attr_names(index, p)
    if (keep_attrs == "auto") {
      attrnms <- intersect(attrnms, .auto_attr_names)
    }
    if ("names" %in% attrnms) {
      name_paths <- c(name_paths, path_to_sub_path(p, "names", is_attr = TRUE))
      name_elt_idxs <- c(name_elt_idxs, i)
    }
    onms <- setdiff(attrnms, .eltwise_attr_names)
    if (length(onms) > 0L) {
      other_nms_list[[i]] <- onms
      other_paths_list[[i]] <- vapply(
        onms,
        function(nm) path_to_sub_path(p, nm, is_attr = TRUE),
        character(1L),
        USE.NAMES = FALSE
      )
    }
  }

  retnames_list <- vector("list", k)
  if (length(name_paths) > 0L) {
    storage.mode(start) <- "double"
    storage.mode(n) <- "double"
    name_union <- paste(name_paths, collapse = "|")
    norm_name_paths <- rdsi_normalize_path(name_union, index)
    name_vals <- .Call(R_rdsi_extract_slice, index@index, name_union, start, n)
    stopifnot(length(name_vals) == length(norm_name_paths))
    for (j in seq_along(name_elt_idxs)) {
      canon <- rdsi_normalize_path(name_paths[j], index)
      idx_m <- match(canon, norm_name_paths)
      if (!is.na(idx_m)) {
        retnames_list[[name_elt_idxs[j]]] <- name_vals[[idx_m]]
      }
    }
  }

  all_other_paths <- unlist(other_paths_list, use.names = FALSE)
  other_vals <- list()
  norm_other_paths <- character(0)
  if (length(all_other_paths) > 0L) {
    other_union <- paste(all_other_paths, collapse = "|")
    norm_other_paths <- rdsi_normalize_path(other_union, index)
    other_vals <- rdsi_extract_objs(index, other_union)
    stopifnot(length(other_vals) == length(norm_other_paths))
  }

  for (i in seq_len(k)) {
    onms <- other_nms_list[[i]]
    if (length(onms) > 0L) {
      canons <- vapply(
        other_paths_list[[i]],
        function(ap) rdsi_normalize_path(ap, index)[1L],
        character(1L),
        USE.NAMES = FALSE
      )
      idxs <- match(canons, norm_other_paths)
      stopifnot(!anyNA(idxs))
      atvals <- other_vals[idxs]
      names(atvals) <- onms
      attributes(ret[[i]]) <- atvals
    }
    if (!is.null(retnames_list[[i]])) {
      names(ret[[i]]) <- retnames_list[[i]]
    }
  }
  ret
}

.handle_slice_attrs <- function(ret, index, rdsipath, keep_attrs, start, n) {
  attrnms <- .get_attr_names(index, rdsipath)
  if (keep_attrs == "auto")
    attrnms <- intersect(attrnms, .auto_attr_names)
  retnames <- .slice_eltwise_attr(index, rdsipath, start, n, "names")
  attrnms <- setdiff(attrnms, .eltwise_attr_names) ## names are handled below
  if (length(attrnms) == 0) return(setNames(ret, retnames))
  atpath <- path_to_sub_path(rdsipath, attrnms, is_attr = TRUE)
  atvals <- rdsi_extract_objs(index, atpath)
  stopifnot(length(atvals) == length(attrnms))
  names(atvals) <- attrnms
  attributes(ret) <- atvals
  names(ret) <- retnames
  ret
}

#' @rdname rdsi_extract_slice
#' @export
rdsi_extract_df_slice <- function(index, rdsipath, start, n, keep_attrs = c("auto", "all", "none")) {
  keep_attrs <- match.arg(keep_attrs)
  index <- indexRDS(index)
  col_path <- path_to_sub_path(rdsipath, "*", is_attr = FALSE)
  colvecs <- rdsi_extract_slice(index, col_path, start = start, n = n, keep_attrs = keep_attrs)
  ## Always preserve all attributes on the data.frame itself (slicing row.names);
  ## keep_attrs controls column attribute retention above.
  attrnms <- setdiff(.get_attr_names(index, rdsipath), "row.names")
  atvals <- list()
  if (length(attrnms) > 0L) {
    atvals <- rdsi_extract_objs(index, path_to_sub_path(rdsipath, attrnms, is_attr = TRUE))
    stopifnot(length(atvals) == length(attrnms))
    names(atvals) <- attrnms
  }
  atvals[["row.names"]] <- .slice_df_rownames(index, rdsipath, start, n)
  attributes(colvecs) <- atvals
  colvecs
}

#' List All Element RDSIPath Expressions in an Index
#'
#' Returns the canonical absolute `RDSIPath` expression for every indexed
#' element (excluding attributes) reachable from `rdsipath` up to `max_depth`
#' levels deep in `index`.
#'
#' @param index (`indexRDS` or `character(1)`)\cr A loaded `indexRDS`
#'     object, or a path to an `.rds` or `.RData` file.
#' @param rdsipath (`character(1)` or `NULL`)\cr An optional `RDSIPath`
#'     expression selecting the starting element(s), or `NULL` (the default)
#'     to start from the root object.
#' @param max_depth (`numeric(1)` or `NULL`)\cr Maximum parent->child depth to
#'     descend from each starting element (`0` returns only the matched
#'     starting element(s) themselves). Defaults to `NULL` (no limit); any
#'     non-`NULL` value must be a single non-negative integer value.
#'
#' @returns For `rdsi_all_elt_paths`, a character vector of canonical
#'     `RDSIPath` expressions that uniquely address each (sub)element
#'     described in `index`. Elements named within their parent are addressed
#'     by name unless their name is empty, `NA`, or contains both `'` and `"`
#'     simultaneously. Such elements, along with unnamed ones, are addressed
#'     by position within their parent. Duplicate names within the same parent
#'     container are disambiguated by occurrence position (e.g., `/a[1]`,
#'     `/a[2]`).
#' @seealso `vignette("rdsipath", package = "indexrds")` for illustrative
#'     `RDSIPath` expressions and common pitfalls; [rdsi_extract_objs()] for
#'     the `RDSIPath` syntax specification.
#' @export
rdsi_all_elt_paths <- function(index, rdsipath = NULL, max_depth = NULL) {
  index <- indexRDS(index)
  if (!is.null(rdsipath)) {
    if (!is.character(rdsipath) || length(rdsipath) != 1L || is.na(rdsipath)) {
      stop("rdsipath must be a single non-NA character string, or NULL.")
    }
  }
  if (!is.null(max_depth)) {
    if (
      !is.numeric(max_depth) ||
        length(max_depth) != 1L ||
        !is.finite(max_depth) ||
        max_depth < 0 ||
        floor(max_depth) != max_depth
    ) {
      stop("max_depth must be a single non-negative integer value, or NULL.")
    }
    storage.mode(max_depth) <- "double"
  }
  .Call(R_rdsi_all_elt_paths, index@index, rdsipath, max_depth)
}

#' @rdname rdsi_all_elt_paths
#' @returns For `rdsi_path_exists`, `TRUE` if `rdsipath` addresses *at least
#'     one* element in `index`, otherwise `FALSE`.
#' @export
rdsi_path_exists <- function(rdsipath, index) {
  length(rdsi_all_elt_paths(index, rdsipath, max_depth = 0)) > 0L
}

#' @rdname rdsi_all_elt_paths
#' @returns For `rdsi_normalize_path`, the canonical paths of all elements
#'     addressed by `rdsipath` (which may include `'*'` wildcard steps).
#' @export
rdsi_normalize_path <- function(rdsipath, index) {
  rdsi_all_elt_paths(index, rdsipath, max_depth = 0)
}

rdsipath_check_parse <- function(rdsipath = NULL) {
  if (
    is.null(rdsipath) ||
      !is.character(rdsipath) ||
      length(rdsipath) != 1L ||
      is.na(rdsipath)
  ) {
    stop("rdsipath must be a single non-NA character string.")
  }
  .Call(R_rdsipath_check_parse, rdsipath)
}

#' Save an R Object as a BGZF-Compressed RDS File
#'
#' Serializes an R object directly into a BGZF (Blocked GNU Zip Format)
#' `.rds` file without creating an intermediate uncompressed file on disk.
#' BGZF files are standard gzip-compatible (readable by base R's [readRDS()])
#' while supporting fast block-level random access and compact `.rdsi` indices
#' in `indexrds`.
#'
#' @param object An R object to serialize.
#' @param file (`character(1)`)\cr Path to the output `.rds` file.
#' @param version (`integer(1)` or `NULL`)\cr RDS serialization format version
#'     (`2L`, `3L`, or `NULL` for R's default).
#' @param compression (`integer(1)`)\cr Deflate compression level from `0L`
#'     (stored) to `9L` (maximum compression). Defaults to `6L`.
#'
#' @returns `NULL`, invisibly (matching [saveRDS()]).
#' @seealso [indexRDS()], [saveRDS()]
#' @export
saveRDS_bgzf <- function(object, file, version = NULL, compression = 6L) {
  if (!is.character(file) || length(file) != 1L || is.na(file) || !nzchar(file)) {
    stop("file must be a single non-empty, non-NA character path.")
  }
  if (!is.null(version)) {
    if (
      !is.numeric(version) || length(version) != 1L || is.na(version) ||
        !(version %in% c(2, 3))
    ) {
      stop("version must be NULL, 2, or 3.")
    }
    version <- as.integer(version)
  }
  if (
    !is.numeric(compression) || length(compression) != 1L ||
      is.na(compression) || floor(compression) != compression ||
      compression < 0 || compression > 9
  ) {
    stop("compression must be an integer between 0 and 9.")
  }
  .Call(R_save_rds_bgzf, object, path.expand(file), version, as.integer(compression))
  invisible(NULL)
}

#' Save an R Object as a Multi-Block XZ-Compressed RDS File
#'
#' Serializes an R object directly into a standard multi-block `.xz` `.rds`
#' file (using `LZMA_FULL_FLUSH` every `block_size` uncompressed bytes) without
#' creating an intermediate uncompressed file on disk. Unlike base R's
#' `saveRDS(..., compress = "xz")` (which writes a single monolithic block),
#' multi-block `.xz` files remain 100% readable by base R's [readRDS()] while
#' enabling fast block-level random access in `indexrds`.
#'
#' @param object An R object to serialize.
#' @param file (`character(1)`)\cr Path to the output `.rds` file.
#' @param block_size (`numeric(1)`)\cr Target uncompressed bytes per `.xz`
#'     block (`>= 1`). Defaults to `1048576` (1 MiB).
#' @param version (`integer(1)` or `NULL`)\cr RDS serialization format version
#'     (`2L`, `3L`, or `NULL` for R's default).
#' @param compression (`integer(1)`)\cr XZ compression preset from `0L` to
#'     `9L`. Defaults to `6L`.
#'
#' @returns `NULL`, invisibly (matching [saveRDS()]).
#' @seealso [rdsi_recompress()], [saveRDS_bgzf()], [indexRDS()]
#' @export
saveRDS_blockxz <- function(
  object,
  file,
  block_size = 1048576,
  version = NULL,
  compression = 6L
) {
  if (!is.character(file) || length(file) != 1L || is.na(file) || !nzchar(file)) {
    stop("file must be a single non-empty, non-NA character path.")
  }
  if (
    !is.numeric(block_size) || length(block_size) != 1L ||
      !is.finite(block_size) || block_size < 1 ||
      floor(block_size) != block_size
  ) {
    stop("block_size must be a single positive integer number of bytes.")
  }
  if (!is.null(version)) {
    if (
      !is.numeric(version) || length(version) != 1L || is.na(version) ||
        !(version %in% c(2, 3))
    ) {
      stop("version must be NULL, 2, or 3.")
    }
    version <- as.integer(version)
  }
  if (
    !is.numeric(compression) || length(compression) != 1L ||
      is.na(compression) || floor(compression) != compression ||
      compression < 0 || compression > 9
  ) {
    stop("compression must be an integer between 0 and 9.")
  }
  .Call(
    R_save_rds_blockxz,
    object,
    path.expand(file),
    as.numeric(block_size),
    version,
    as.integer(compression)
  )
  invisible(NULL)
}

#' Losslessly Recompress an Existing RDS or RData File to BGZF or Multi-Block XZ
#'
#' Streams the uncompressed serialization bytes of an existing `.rds` or
#' `.RData` file (uncompressed, `gzip`, `bgzf`, `bzip2`, or `xz`) directly into
#' a random-access-friendly BGZF or multi-block XZ file without deserializing
#' the R object.
#'
#' @param file (`character(1)`)\cr Path to the existing `.rds` or `.RData` file.
#' @param out_file (`character(1)`)\cr Path to write the recompressed file
#'     (must differ from `file`).
#' @param format (`character(1)`)\cr Target compression format: `"auto"`
#'     (default: upgrades `xz` to `"blockxz"` and all other formats to `"bgzf"`),
#'     `"bgzf"`, or `"blockxz"`.
#' @param block_size (`numeric(1)`)\cr Target uncompressed bytes per `.xz`
#'     block when writing `"blockxz"` (ignored for `"bgzf"`). Defaults to
#'     `1048576` (1 MiB).
#' @param compression (`integer(1)`)\cr Compression level from `0L` to `9L`.
#'     Defaults to `6L`.
#'
#' @returns `out_file`, invisibly.
#' @seealso [saveRDS_bgzf()], [saveRDS_blockxz()], [indexRDS()]
#' @export
rdsi_recompress <- function(
  file,
  out_file,
  format = c("auto", "bgzf", "blockxz"),
  block_size = 1048576,
  compression = 6L
) {
  if (!is.character(file) || length(file) != 1L || is.na(file) || !nzchar(file)) {
    stop("file must be a single non-empty, non-NA character path.")
  }
  if (!is.character(out_file) || length(out_file) != 1L || is.na(out_file) || !nzchar(out_file)) {
    stop("out_file must be a single non-empty, non-NA character path.")
  }
  if (!file.exists(file)) {
    stop("file ", file, " does not exist.")
  }
  src_norm <- normalizePath(file, mustWork = TRUE)
  dst_exp <- path.expand(out_file)
  if (file.exists(dst_exp) && identical(src_norm, normalizePath(dst_exp, mustWork = TRUE))) {
    stop("out_file must differ from file.")
  }
  format <- match.arg(format)
  mode_code <- switch(format, auto = 0L, bgzf = 2L, blockxz = 4L)
  if (
    !is.numeric(block_size) || length(block_size) != 1L ||
      !is.finite(block_size) || block_size < 1 ||
      floor(block_size) != block_size
  ) {
    stop("block_size must be a single positive integer number of bytes.")
  }
  if (
    !is.numeric(compression) || length(compression) != 1L ||
      is.na(compression) || floor(compression) != compression ||
      compression < 0 || compression > 9
  ) {
    stop("compression must be an integer between 0 and 9.")
  }
  .Call(
    R_rdsi_recompress,
    src_norm,
    dst_exp,
    mode_code,
    as.numeric(block_size),
    as.integer(compression)
  )
  invisible(out_file)
}

make_weak_ref <- function(key = new.env(parent = emptyenv()), val = NULL) {
  .Call(R_make_weak_ref, key, val)
}

# rdsi_data_row_slice <- function(index, rdsipath, cols = NULL, start, n) {
#     index <- indexRDS(index) ## no-op if already an index
#     cls <- rdsi_extract_obj(paste0(rdsipath, "/@class"))
#     if (length(cls) == 0) {
#         stop("(sub)object at rdsipath ", rdsipath,
#              " does not appear to be a data.frame (no class attribute).")
#     }
#     if (!any(cls == "data.frame")) {
#         stop("(sub)object at rdsipath ", rdsipath,
#              "'s class does not appear to inherit from data.frame")
#     }
#     nms <- rdsi_extract_objs(index, paste0(rdsipath), "/@names")
#     if (!is.null(cols) && !all(cols %in% nms)) {
#         stop("Some specified column(s) [",
#              paste(setdiff(cols, nms),
#                    collapse = ", "),
#              "] not present in data.frame at ",
#              rdsipath)

#     e

# }
